/*
 * wifipick — Pure-Wayland iwd Wi-Fi popover & network manager built on wl_card.h
 *
 * Compact mode (left-click): pill-anchored popover — radio toggle, scan, expand + top 5 networks.
 * Full mode (--full / Tab):  centered modal — live scan, available + saved networks with explicit x forget.
 * Inline passphrase prompt supports caret, UTF-8, Ctrl+V paste, show/hide eye, and error feedback. 0 MB idle.
 */

#include "wl_card.h"
#include <dirent.h>
#include <pthread.h>
#include <sys/wait.h>

#define COMPACT_W  320.0
#define FULL_W     430.0
#define PAD_X      16.0
#define PAD_TOP    14.0
#define PAD_BOT    12.0
#define HDR_H      26.0
#define ROW_H      32.0
#define BTN_SZ     24.0
#define MAX_CARD_H 560.0
#define MAX_NETS   24

typedef struct {
    char ssid[96];
    char security[24];
    int bars; /* 1..4 */
    bool connected;
    bool known;
} WifiNet;

typedef struct {
    bool full;
    char dev[32];
    bool powered;
    char state[32];
    char ip[48];
    char connected_ssid[96];
    bool scanning;

    WifiNet nets[MAX_NETS];
    int nnets;
    char known[MAX_NETS][96];
    int nknown;

    /* Inline passphrase prompt */
    bool ask_pass;
    bool show_pass;
    char pass_ssid[96];
    char pass_buf[192];
    size_t pass_len;

    pthread_mutex_t mu;
    char busy_ssid[96];
    char busy_label[32];
    char err_ssid[96];
    char err_label[32];
    double err_until_ms;
    bool dirty_from_worker;

    /* Layout & scrolling */
    double body_y, body_h, content_h, scroll_y, max_scroll;
    double net_y[MAX_NETS];
    double known_y[MAX_NETS];
    double sw_x, sw_y;
    double mode_x, mode_y;
    double scan_x, scan_y;
    double eye_x, eye_y;

    /* Interaction */
    int kb_idx;
    int hov_net;
    int hov_known;
    int hov_forget;
    bool hov_switch;
    bool hov_mode;
    bool hov_scan;
    bool hov_eye;
} WifiState;

static void strip_ansi(char *s) {
    char *r = s, *w = s;
    while (*r) {
        if (*r == '\033' && r[1] == '[') {
            r += 2;
            while (*r && !((*r >= 'A' && *r <= 'Z') || (*r >= 'a' && *r <= 'z'))) r++;
            if (*r) r++;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
}

static void trim_ws(char *s) {
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t l = strlen(s);
    while (l > 0 && isspace((unsigned char)s[l - 1])) s[--l] = '\0';
}

static bool is_known_ssid(const WifiState *s, const char *ssid) {
    for (int i = 0; i < s->nknown; i++) {
        if (strcmp(s->known[i], ssid) == 0) return true;
    }
    return false;
}

static void detect_dev(WifiState *s) {
    snprintf(s->dev, sizeof(s->dev), "wlan0");
    DIR *d = opendir("/sys/class/net");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[PATH_MAX];
        snprintf(p, sizeof(p), "/sys/class/net/%s/wireless", e->d_name);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(s->dev, sizeof(s->dev), "%.31s", e->d_name);
            break;
        }
    }
    closedir(d);
}

static bool read_wifi_powered(const char *dev) {
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "/sys/class/net/%s/flags", dev);
    FILE *f = fopen(p, "r");
    if (f) {
        unsigned int flags = 0;
        bool ok = (fscanf(f, "%x", &flags) == 1);
        fclose(f);
        if (ok) return (flags & 0x1) != 0; /* IFF_UP */
    }
    return true;
}

static void wifi_set_powered(WifiState *s, bool on) {
    pid_t p = fork();
    if (p == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        char *argv[] = { "iwctl", "device", s->dev, "set-property", "Powered", on ? "on" : "off", NULL };
        execvp("iwctl", argv);
        _exit(127);
    } else if (p > 0) {
        waitpid(p, NULL, 0);
    }
    s->powered = on;
}

static void wifi_refresh(WifiState *s) {
    s->state[0] = '\0'; s->ip[0] = '\0'; s->connected_ssid[0] = '\0';
    s->scanning = false; s->nnets = 0; s->nknown = 0;
    s->powered = read_wifi_powered(s->dev);

    char cmd[256], line[512];

    /* 1. Station status */
    if (s->powered) {
        snprintf(cmd, sizeof(cmd), "iwctl station %s show 2>/dev/null", s->dev);
        FILE *fp = popen(cmd, "r");
        if (fp) {
            while (fgets(line, sizeof(line), fp)) {
                strip_ansi(line);
                char *v = NULL;
                if ((v = strstr(line, "Scanning"))) {
                    v += 8; trim_ws(v);
                    s->scanning = (strcmp(v, "yes") == 0);
                } else if ((v = strstr(line, "State"))) {
                    v += 5; trim_ws(v);
                    snprintf(s->state, sizeof(s->state), "%s", v);
                } else if ((v = strstr(line, "Connected network"))) {
                    v += 17; trim_ws(v);
                    snprintf(s->connected_ssid, sizeof(s->connected_ssid), "%s", v);
                } else if ((v = strstr(line, "IPv4 address"))) {
                    v += 12; trim_ws(v);
                    snprintf(s->ip, sizeof(s->ip), "%s", v);
                }
            }
            pclose(fp);
        }
    }

    /* 2. Known networks */
    FILE *fp = popen("iwctl known-networks list 2>/dev/null", "r");
    if (fp) {
        int dashes = 0;
        while (fgets(line, sizeof(line), fp)) {
            strip_ansi(line);
            if (strstr(line, "----")) { dashes++; continue; }
            if (dashes < 2) continue;
            trim_ws(line);
            if (!line[0]) continue;
            char *sep = strstr(line, "  ");
            if (sep) *sep = '\0';
            trim_ws(line);
            if (line[0] && s->nknown < MAX_NETS) {
                snprintf(s->known[s->nknown++], 96, "%.95s", line);
            }
        }
        pclose(fp);
    }

    if (!s->powered) return;

    /* 3. Available networks (exact 1/100 dBm RSSI) */
    snprintf(cmd, sizeof(cmd), "iwctl station %s get-networks rssi-dbms 2>/dev/null", s->dev);
    fp = popen(cmd, "r");
    if (fp) {
        int dashes = 0;
        while (fgets(line, sizeof(line), fp)) {
            strip_ansi(line);
            if (strstr(line, "----")) { dashes++; continue; }
            if (dashes < 2) continue;
            char *p = line;
            bool conn = false;
            while (*p == ' ') p++;
            if (*p == '>') { conn = true; p++; }
            while (*p == ' ') p++;
            if (!*p || *p == '\n') continue;

            size_t len = strlen(p);
            while (len > 0 && isspace((unsigned char)p[len - 1])) p[--len] = '\0';
            if (len == 0) continue;

            char *sig_end = p + len;
            char *sig_start = sig_end;
            while (sig_start > p && !isspace((unsigned char)sig_start[-1])) sig_start--;
            int rssi = atoi(sig_start);
            int bars = 1;
            if (rssi >= -5500) bars = 4;
            else if (rssi >= -6700) bars = 3;
            else if (rssi >= -7800) bars = 2;

            char *sec_end = sig_start;
            while (sec_end > p && isspace((unsigned char)sec_end[-1])) sec_end--;
            char *sec_start = sec_end;
            while (sec_start > p && !isspace((unsigned char)sec_start[-1])) sec_start--;

            char sec[24] = {0};
            size_t seclen = (size_t)(sec_end - sec_start);
            if (seclen >= sizeof(sec)) seclen = sizeof(sec) - 1;
            memcpy(sec, sec_start, seclen);

            char *ssid_end = sec_start;
            while (ssid_end > p && isspace((unsigned char)ssid_end[-1])) ssid_end--;
            *ssid_end = '\0';
            if (!p[0] || s->nnets >= MAX_NETS) continue;

            WifiNet *n = &s->nets[s->nnets++];
            snprintf(n->ssid, sizeof(n->ssid), "%s", p);
            snprintf(n->security, sizeof(n->security), "%s", sec);
            n->bars = bars;
            n->connected = conn || (s->connected_ssid[0] && strcmp(s->connected_ssid, n->ssid) == 0);
            n->known = is_known_ssid(s, n->ssid);
        }
        pclose(fp);
    }
}

static void trigger_scan(WifiState *s) {
    if (!s->powered) return;
    pid_t p = fork();
    if (p == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        char *argv[] = { "iwctl", "station", s->dev, "scan", NULL };
        execvp("iwctl", argv);
        _exit(127);
    } else if (p > 0) {
        waitpid(p, NULL, WNOHANG);
    }
    s->scanning = true;
}

typedef struct {
    WifiState *s;
    char dev[32];
    char ssid[96];
    char pass[192];
    int action; /* 0=connect, 1=disconnect, 2=forget */
} WifiTask;

static void *wifi_worker(void *arg) {
    WifiTask *t = (WifiTask *)arg;
    int ok = 0;
    pid_t p = fork();
    if (p == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        if (t->action == 0) {
            if (t->pass[0]) {
                char *argv[] = { "iwctl", "--passphrase", t->pass, "station", t->dev, "connect", t->ssid, NULL };
                execvp("iwctl", argv);
            } else {
                char *argv[] = { "iwctl", "station", t->dev, "connect", t->ssid, NULL };
                execvp("iwctl", argv);
            }
        } else if (t->action == 1) {
            char *argv[] = { "iwctl", "station", t->dev, "disconnect", NULL };
            execvp("iwctl", argv);
        } else if (t->action == 2) {
            char *argv[] = { "iwctl", "known-networks", t->ssid, "forget", NULL };
            execvp("iwctl", argv);
        }
        _exit(127);
    } else if (p > 0) {
        int st = 0;
        if (waitpid(p, &st, 0) > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0) ok = 1;
    }

    pthread_mutex_lock(&t->s->mu);
    t->s->busy_ssid[0] = '\0';
    t->s->busy_label[0] = '\0';
    if (!ok && t->action == 0) {
        snprintf(t->s->err_ssid, sizeof(t->s->err_ssid), "%s", t->ssid);
        snprintf(t->s->err_label, sizeof(t->s->err_label), "%s", t->pass[0] ? "wrong password" : "failed");
        t->s->err_until_ms = wl_now_ms() + 2800.0;
    }
    t->s->dirty_from_worker = true;
    pthread_mutex_unlock(&t->s->mu);
    free(t);
    return NULL;
}

static void start_wifi_task(WlCard *card, WifiState *s, const char *ssid, const char *pass, int action, const char *lbl) {
    pthread_mutex_lock(&s->mu);
    if (s->busy_ssid[0]) { pthread_mutex_unlock(&s->mu); return; }
    snprintf(s->busy_ssid, sizeof(s->busy_ssid), "%s", ssid);
    snprintf(s->busy_label, sizeof(s->busy_label), "%s", lbl);
    s->err_ssid[0] = '\0';
    pthread_mutex_unlock(&s->mu);

    WifiTask *t = calloc(1, sizeof(WifiTask));
    t->s = s;
    snprintf(t->dev, sizeof(t->dev), "%s", s->dev);
    snprintf(t->ssid, sizeof(t->ssid), "%s", ssid);
    if (pass) snprintf(t->pass, sizeof(t->pass), "%s", pass);
    t->action = action;

    card->tick_ms = 400;
    pthread_t tid;
    if (pthread_create(&tid, NULL, wifi_worker, t) == 0) pthread_detach(tid);
    else free(t);
    wl_card_redraw(card);
}

static int vis_nets(const WifiState *s) {
    int lim = s->full ? 12 : 5;
    return s->nnets > lim ? lim : s->nnets;
}

static int total_kb_rows(const WifiState *s) {
    if (!s->powered || s->ask_pass) return 0;
    return vis_nets(s) + (s->full ? s->nknown : 0);
}

static void sync_size(WlCard *card, WifiState *s) {
    card->anchor = s->full ? WL_ANCHOR_CENTER : WL_ANCHOR_TOP_CURSOR;
    double w = s->full ? FULL_W : COMPACT_W;
    double bh = 0.0;

    if (s->ask_pass) {
        bh = 68.0;
    } else if (!s->powered) {
        bh = 28.0;
    } else {
        int nn = vis_nets(s);
        if (nn == 0) nn = 1;
        bh += nn * (ROW_H + 2.0);
        if (s->full) {
            bh += 20.0 + 24.0;
            int nk = s->nknown > 0 ? s->nknown : 1;
            bh += nk * (ROW_H + 2.0);
        }
    }

    s->content_h = bh;
    s->body_y = PAD_TOP + HDR_H + 4.0;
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

static void cb_before_loop(WlCard *card, void *ud) {
    WifiState *s = (WifiState *)ud;
    detect_dev(s);
    wifi_refresh(s);
    if (s->full && s->powered) {
        trigger_scan(s);
        card->tick_ms = 1800;
    }
    sync_size(card, s);
}

static void cb_tick(WlCard *card, void *ud) {
    WifiState *s = (WifiState *)ud;
    bool dirty = false, busy = false, has_err = false;
    double now = wl_now_ms();
    pthread_mutex_lock(&s->mu);
    dirty = s->dirty_from_worker;
    s->dirty_from_worker = false;
    busy = (s->busy_ssid[0] != '\0');
    if (s->err_ssid[0] && now >= s->err_until_ms) {
        s->err_ssid[0] = '\0';
        dirty = true;
    }
    has_err = (s->err_ssid[0] != '\0');
    pthread_mutex_unlock(&s->mu);

    if (dirty || s->scanning) {
        wifi_refresh(s);
        sync_size(card, s);
        wl_card_redraw(card);
    }
    if (!busy && !s->scanning && !has_err) card->tick_ms = 0;
    else if (!busy && s->scanning) card->tick_ms = 1800;
    else card->tick_ms = 400;
}

static void cb_draw(WlCard *card, cairo_t *cr, void *ud) {
    WifiState *s = (WifiState *)ud;
    const WlTheme *t = &card->theme;
    double x = PAD_X, w = card->card_w - 2.0 * PAD_X;
    double hy = PAD_TOP + HDR_H * 0.5 - 2.0;

    char bssid[96], blbl[32], essid[96], elbl[32];
    pthread_mutex_lock(&s->mu);
    snprintf(bssid, sizeof(bssid), "%s", s->busy_ssid);
    snprintf(blbl, sizeof(blbl), "%s", s->busy_label);
    snprintf(essid, sizeof(essid), "%s", s->err_ssid);
    snprintf(elbl, sizeof(elbl), "%s", s->err_label);
    pthread_mutex_unlock(&s->mu);

    /* ---- Header: Wi-Fi left, [scan] [expand] [switch] right ---- */
    wl_draw_text(card, cr, "Wi-Fi", x + 2.0, hy, 13.0, true, t->fg_bright, WL_ALIGN_LEFT);

    s->sw_x = x + w - 28.0; s->sw_y = hy - 7.5;
    wl_draw_switch(card, cr, s->sw_x, s->sw_y, s->powered, s->hov_switch);

    s->mode_x = s->sw_x - BTN_SZ - 8.0; s->mode_y = hy - BTN_SZ * 0.5;
    wl_draw_icon_btn(card, cr, s->full ? "󰊔" : "󰊓", s->mode_x, s->mode_y, BTN_SZ, 12.5, s->hov_mode, false);

    s->scan_x = s->mode_x - BTN_SZ - 2.0; s->scan_y = hy - BTN_SZ * 0.5;
    if (s->powered && !s->ask_pass) {
        wl_draw_icon_btn(card, cr, "󰑐", s->scan_x, s->scan_y, BTN_SZ, 13.5, s->hov_scan, s->scanning);
    }

    /* ---- Scrollable body ---- */
    cairo_save(cr);
    cairo_rectangle(cr, x - 2.0, s->body_y - 2.0, w + 4.0, s->body_h + 4.0);
    cairo_clip(cr);

    double y = s->body_y - s->scroll_y;
    s->eye_x = -1e6; s->eye_y = -1e6;

    if (s->ask_pass) {
        char prompt[128];
        snprintf(prompt, sizeof(prompt), "Password for %s", s->pass_ssid);
        wl_draw_text_ellipsis(card, cr, prompt, x + 2.0, y + 10.0, w - 4.0, 12.0, true, t->fg_bright);
        y += 26.0;

        wl_rounded_rect(cr, x + 0.5, y + 0.5, w - 1.0, 34.0, t->inner_radius);
        wl_set_color(cr, t->surface);
        cairo_fill_preserve(cr);
        wl_set_color(cr, t->accent);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        wl_draw_icon(card, cr, "❯", x + 14.0, y + 17.0, 12.0, true, t->accent);

        char shown[192];
        if (s->pass_len == 0) {
            shown[0] = '\0';
        } else if (s->show_pass) {
            snprintf(shown, sizeof(shown), "%s", s->pass_buf);
        } else {
            /* Count UTF-8 codepoints for bullets */
            size_t nc = 0;
            for (size_t i = 0; i < s->pass_len; i++) {
                if (((unsigned char)s->pass_buf[i] & 0xc0) != 0x80) nc++;
            }
            if (nc > 44) nc = 44;
            size_t pos = 0;
            for (size_t i = 0; i < nc && pos + 3 < sizeof(shown); i++) {
                memcpy(shown + pos, "•", 3);
                pos += 3;
            }
            shown[pos] = '\0';
        }

        double max_tw = w - 64.0;
        double adv = 0.0;
        if (s->pass_len > 0) {
            cairo_save(cr);
            cairo_rectangle(cr, x + 26.0, y + 2.0, max_tw, 30.0);
            cairo_clip(cr);
            adv = wl_draw_text(card, cr, shown, x + 26.0, y + 17.0, 12.0, false, t->fg_bright, WL_ALIGN_LEFT);
            cairo_restore(cr);
        } else {
            wl_draw_text(card, cr, "Passphrase", x + 26.0, y + 17.0, 12.0, false, t->muted, WL_ALIGN_LEFT);
        }

        /* Crisp caret */
        double caret_x = x + 26.0 + (adv > max_tw ? max_tw : adv) + 1.5;
        wl_set_color(cr, t->accent);
        cairo_rectangle(cr, floor(caret_x), floor(y + 10.0), 1.5, 14.0);
        cairo_fill(cr);

        s->eye_x = x + w - 28.0; s->eye_y = y + 5.0;
        wl_draw_icon_btn(card, cr, s->show_pass ? "󰈉" : "󰈈", s->eye_x, s->eye_y, BTN_SZ, 13.0, s->hov_eye, s->show_pass);
    } else if (!s->powered) {
        wl_draw_text(card, cr, "Wi-Fi is off", x + 8.0, y + 14.0, 12.0, false, t->muted, WL_ALIGN_LEFT);
    } else {
        int nn = vis_nets(s);
        if (nn == 0) {
            wl_draw_text(card, cr, s->scanning ? "Scanning…" : "No networks found",
                         x + 8.0, y + ROW_H * 0.5, 12.0, false, t->muted, WL_ALIGN_LEFT);
            y += ROW_H + 2.0;
        } else {
            for (int i = 0; i < nn; i++) {
                s->net_y[i] = y;
                WifiNet *n = &s->nets[i];
                bool hot = (s->hov_net == i || s->kb_idx == i);
                wl_draw_row_bg(card, cr, x, y, w, ROW_H, hot);
                double cy = y + ROW_H * 0.5;
                wl_draw_status_dot(card, cr, x + 12.0, cy, n->connected);

                bool show_ip = (n->connected && s->ip[0] && !bssid[0] && !essid[0]);
                double right_res = show_ip ? 136.0 : 62.0;
                wl_draw_text_ellipsis(card, cr, n->ssid, x + 24.0, cy, w - right_res - 24.0, 12.0, n->connected,
                                      (n->connected || hot) ? t->fg_bright : t->fg);

                if (bssid[0] && strcmp(bssid, n->ssid) == 0) {
                    wl_draw_text(card, cr, blbl, x + w - 10.0, cy, 11.0, false, t->muted, WL_ALIGN_RIGHT);
                } else if (essid[0] && strcmp(essid, n->ssid) == 0) {
                    wl_draw_text(card, cr, elbl, x + w - 10.0, cy, 11.0, false, t->warn, WL_ALIGN_RIGHT);
                } else {
                    wl_draw_signal_bars(card, cr, x + w - 26.0, cy, n->bars);
                    if (show_ip) {
                        wl_draw_text(card, cr, s->ip, x + w - 34.0, cy, 10.5, false, t->muted, WL_ALIGN_RIGHT);
                    } else if (strcmp(n->security, "open") != 0 && !n->connected) {
                        wl_draw_icon(card, cr, "󰌾", x + w - 37.0, cy, 11.0, false, t->muted);
                    }
                }
                y += ROW_H + 2.0;
            }
        }

        if (s->full) {
            y += 8.0;
            wl_draw_divider(card, cr, x, y, w);
            y += 12.0;

            wl_draw_text(card, cr, "Saved", x + 2.0, y + 10.0, 12.5, true, t->fg_bright, WL_ALIGN_LEFT);
            y += 24.0;

            if (s->nknown == 0) {
                wl_draw_text(card, cr, "No saved networks", x + 8.0, y + ROW_H * 0.5, 11.5, false, t->muted, WL_ALIGN_LEFT);
                y += ROW_H + 2.0;
            } else {
                for (int i = 0; i < s->nknown; i++) {
                    s->known_y[i] = y;
                    bool hot = (s->hov_known == i || s->kb_idx == nn + i);
                    bool is_cur = (s->connected_ssid[0] && strcmp(s->connected_ssid, s->known[i]) == 0);
                    wl_draw_row_bg(card, cr, x, y, w, ROW_H, hot);
                    double cy = y + ROW_H * 0.5;
                    wl_draw_status_dot(card, cr, x + 12.0, cy, is_cur);
                    wl_draw_text_ellipsis(card, cr, s->known[i], x + 24.0, cy, w - 58.0, 12.0, is_cur,
                                          (is_cur || hot) ? t->fg_bright : t->fg);

                    if (s->hov_known == i) {
                        double fx = x + w - 24.0, fy = cy - 11.0;
                        WlColor fc = (s->hov_forget == i) ? t->accent : t->muted;
                        wl_draw_icon(card, cr, "󰅖", fx + 11.0, fy + 11.0, 13.0, false, fc);
                    }
                    y += ROW_H + 2.0;
                }
            }
        }
    }

    cairo_restore(cr);
    wl_draw_scrollbar(card, cr, card->card_w - 6.0, s->body_y, s->body_h, s->scroll_y, s->max_scroll);
}

static bool hit(double cx, double cy, double x, double y, double w, double h) {
    return cx >= x && cx <= x + w && cy >= y && cy <= y + h;
}

static bool cb_motion(WlCard *card, double cx, double cy, void *ud) {
    WifiState *s = (WifiState *)ud;
    int on = s->hov_net, ok = s->hov_known, of = s->hov_forget;
    bool os = s->hov_switch, om = s->hov_mode, osc = s->hov_scan, oe = s->hov_eye;

    s->hov_net = -1; s->hov_known = -1; s->hov_forget = -1;
    s->hov_switch = hit(cx, cy, s->sw_x - 3, s->sw_y - 4, 34, 23);
    s->hov_mode   = hit(cx, cy, s->mode_x, s->mode_y, BTN_SZ, BTN_SZ);
    s->hov_scan   = (s->powered && !s->ask_pass && hit(cx, cy, s->scan_x, s->scan_y, BTN_SZ, BTN_SZ));
    s->hov_eye    = (s->ask_pass && hit(cx, cy, s->eye_x, s->eye_y, BTN_SZ, BTN_SZ));

    if (s->powered && !s->ask_pass && cy >= s->body_y && cy <= s->body_y + s->body_h &&
        cx >= PAD_X && cx <= card->card_w - PAD_X) {
        int nn = vis_nets(s);
        for (int i = 0; i < nn; i++) {
            if (cy >= s->net_y[i] && cy <= s->net_y[i] + ROW_H) { s->hov_net = i; break; }
        }
        if (s->full && s->hov_net < 0) {
            double fx0 = card->card_w - PAD_X - 26.0;
            for (int i = 0; i < s->nknown; i++) {
                if (cy >= s->known_y[i] && cy <= s->known_y[i] + ROW_H) {
                    s->hov_known = i;
                    if (cx >= fx0) s->hov_forget = i;
                    break;
                }
            }
        }
    }

    if (s->hov_net >= 0 || s->hov_known >= 0) s->kb_idx = -1;

    if (on != s->hov_net || ok != s->hov_known || of != s->hov_forget ||
        os != s->hov_switch || om != s->hov_mode || osc != s->hov_scan || oe != s->hov_eye) {
        wl_card_redraw(card);
    }
    return s->hov_net >= 0 || s->hov_known >= 0 || s->hov_switch || s->hov_mode || s->hov_scan || s->hov_eye;
}

static void toggle_full(WlCard *card, WifiState *s) {
    s->full = !s->full;
    s->scroll_y = 0.0;
    s->kb_idx = -1;
    if (s->full && s->powered) { trigger_scan(s); card->tick_ms = 1800; }
    wifi_refresh(s);
    sync_size(card, s);
}

static void activate_net(WlCard *card, WifiState *s, int idx) {
    if (idx < 0 || idx >= vis_nets(s)) return;
    WifiNet *n = &s->nets[idx];
    if (n->connected) {
        start_wifi_task(card, s, n->ssid, NULL, 1, "disconnecting…");
    } else if (n->known || strcmp(n->security, "open") == 0) {
        start_wifi_task(card, s, n->ssid, NULL, 0, "connecting…");
    } else {
        s->ask_pass = true;
        s->show_pass = false;
        snprintf(s->pass_ssid, sizeof(s->pass_ssid), "%s", n->ssid);
        s->pass_buf[0] = '\0';
        s->pass_len = 0;
        sync_size(card, s);
    }
}

static void cb_click(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    (void)cx; (void)cy;
    WifiState *s = (WifiState *)ud;
    if (btn != BTN_LEFT) return;

    if (s->hov_switch) {
        s->ask_pass = false;
        wifi_set_powered(s, !s->powered);
        wifi_refresh(s);
        if (s->full && s->powered) { trigger_scan(s); card->tick_ms = 1800; }
        sync_size(card, s);
        return;
    }
    if (s->hov_mode) { s->ask_pass = false; toggle_full(card, s); return; }
    if (s->ask_pass) {
        if (s->hov_eye) { s->show_pass = !s->show_pass; wl_card_redraw(card); }
        return;
    }
    if (s->hov_scan) { trigger_scan(s); card->tick_ms = 1500; wl_card_redraw(card); return; }
    if (s->hov_net >= 0) { activate_net(card, s, s->hov_net); return; }
    if (s->full && s->hov_forget >= 0 && s->hov_forget < s->nknown) {
        start_wifi_task(card, s, s->known[s->hov_forget], NULL, 2, "forgetting…");
        return;
    }
    if (s->full && s->hov_known >= 0 && s->hov_known < s->nknown) {
        start_wifi_task(card, s, s->known[s->hov_known], NULL, 0, "connecting…");
        return;
    }
}

static void cb_scroll(WlCard *card, double cx, double cy, double dy, void *ud) {
    (void)cx; (void)cy;
    WifiState *s = (WifiState *)ud;
    if (s->max_scroll <= 0.5) return;
    s->scroll_y += dy * 2.5;
    if (s->scroll_y < 0.0) s->scroll_y = 0.0;
    if (s->scroll_y > s->max_scroll) s->scroll_y = s->max_scroll;
    wl_card_redraw(card);
}

static void paste_clipboard(WifiState *s) {
    FILE *fp = popen("wl-paste -n 2>/dev/null", "r");
    if (!fp) return;
    char tmp[192];
    size_t n = fread(tmp, 1, sizeof(tmp) - 1, fp);
    pclose(fp);
    for (size_t i = 0; i < n && s->pass_len + 1 < sizeof(s->pass_buf); i++) {
        if (tmp[i] == '\r' || tmp[i] == '\n') break;
        s->pass_buf[s->pass_len++] = tmp[i];
    }
    s->pass_buf[s->pass_len] = '\0';
}

static void cb_key(WlCard *card, xkb_keysym_t sym, const char *utf8, bool ctrl, bool shift, void *ud) {
    (void)shift;
    WifiState *s = (WifiState *)ud;
    if (s->ask_pass) {
        if (sym == XKB_KEY_Escape) {
            s->ask_pass = false;
            sync_size(card, s);
        } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            if (s->pass_len > 0) {
                char ssid[96], pass[192];
                snprintf(ssid, sizeof(ssid), "%s", s->pass_ssid);
                snprintf(pass, sizeof(pass), "%s", s->pass_buf);
                s->ask_pass = false;
                s->pass_buf[0] = '\0'; s->pass_len = 0;
                sync_size(card, s);
                start_wifi_task(card, s, ssid, pass, 0, "connecting…");
            }
        } else if (ctrl && (sym == XKB_KEY_v || sym == XKB_KEY_V)) {
            paste_clipboard(s);
            wl_card_redraw(card);
        } else if (sym == XKB_KEY_BackSpace) {
            if (s->pass_len > 0) {
                s->pass_len--;
                while (s->pass_len > 0 && (((unsigned char)s->pass_buf[s->pass_len] & 0xc0) == 0x80)) {
                    s->pass_len--;
                }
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

    int tot = total_kb_rows(s);
    int nn = vis_nets(s);
    switch (sym) {
        case XKB_KEY_Escape:
        case XKB_KEY_q:
            wl_card_quit(card);
            return;
        case XKB_KEY_Tab:
            toggle_full(card, s);
            return;
        case XKB_KEY_r:
            if (s->powered) { trigger_scan(s); card->tick_ms = 1500; wl_card_redraw(card); }
            return;
        case XKB_KEY_Down:
        case XKB_KEY_j:
            if (tot > 0) { s->kb_idx = (s->kb_idx + 1) % tot; s->hov_net = -1; s->hov_known = -1; wl_card_redraw(card); }
            return;
        case XKB_KEY_Up:
        case XKB_KEY_k:
            if (tot > 0) { s->kb_idx = (s->kb_idx <= 0) ? (tot - 1) : (s->kb_idx - 1); s->hov_net = -1; s->hov_known = -1; wl_card_redraw(card); }
            return;
        case XKB_KEY_Return:
        case XKB_KEY_KP_Enter:
        case XKB_KEY_space:
            if (s->kb_idx >= 0 && s->kb_idx < nn) activate_net(card, s, s->kb_idx);
            else if (s->full && s->kb_idx >= nn && s->kb_idx < tot) {
                start_wifi_task(card, s, s->known[s->kb_idx - nn], NULL, 0, "connecting…");
            }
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

    WifiState s;
    memset(&s, 0, sizeof(s));
    pthread_mutex_init(&s.mu, NULL);
    s.full = full;
    s.kb_idx = -1;
    s.hov_net = -1; s.hov_known = -1; s.hov_forget = -1;

    WlCard card;
    memset(&card, 0, sizeof(card));
    card.app_name   = "wifipick";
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
        .on_scroll      = cb_scroll,
        .on_key         = cb_key,
        .on_tick        = cb_tick,
    };

    int rc = wl_card_run(&card);
    pthread_mutex_destroy(&s.mu);
    return rc;
}
