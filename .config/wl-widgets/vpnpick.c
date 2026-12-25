/*
 * vpnpick — Pure-Wayland WireGuard / Proton VPN popover built on wl_card.h
 *
 * Left-click Waybar VPN pill: pill-anchored Void Rose popover (0 MB idle).
 *   - Header: "VPN" + ping refresh button + native toggle switch
 *   - Fastest row: probes direct-ISP latency across all profiles & connects lowest ping
 *   - Server rows: active white dot, crisp 2-letter country code, clean server label, live ms
 *   - Clicking active server disconnects; clicking another server switches cleanly
 *   - Keyboard: Up/Down/j/k, Enter/Space, r (re-ping), Esc/q
 */

#include "wl_card.h"
#include <pthread.h>
#include <sys/wait.h>

#define CARD_W     324.0
#define PAD_X      16.0
#define PAD_TOP    14.0
#define PAD_BOT    12.0
#define HDR_H      26.0
#define ROW_H      32.0
#define BTN_SZ     24.0
#define MAX_CARD_H 480.0
#define MAX_PROFS  48

#define PING_FADE_MS 180.0

typedef struct {
    char name[32];
    char cc[8];
    char label[96];
    char endpoint[64];
    bool active;
    int ping_ms; /* 0 = pending, >0 = measured ms, -1 = timeout/unreachable */
    double ping_arrived_ms; /* timestamp when ping_ms arrived for smooth per-row fade-in */
} VpnProf;

typedef struct {
    VpnProf profs[MAX_PROFS];
    int nprof;
    bool connected;
    char active_name[32];
    double best_arrived_ms;

    pthread_mutex_t mu;
    bool probing;
    bool busy;
    char busy_target[32]; /* "" = toggle/down, "__fastest__" = fastest, or profile name */
    char busy_label[32];
    char err_target[32];
    char err_label[48];
    double err_until_ms;
    bool dirty_list;
    bool dirty_ping;
    int ping_results[MAX_PROFS];
    char ping_names[MAX_PROFS][32];
    int nping;

    /* Layout */
    double body_y, body_h, content_h, scroll_y, max_scroll;
    double sw_x, sw_y, ref_x, ref_y;
    double fast_y;
    double prof_y[MAX_PROFS];

    /* Interaction */
    int kb_idx;  /* 0 = Fastest, 1..nprof = servers */
    int hov_row; /* -1 = none, 0 = Fastest, 1..nprof = servers */
    bool hov_switch;
    bool hov_ref;
} VpnState;

static const char *wg_switch_bin(void) {
    if (access("/usr/local/bin/wg-switch", X_OK) == 0) return "/usr/local/bin/wg-switch";
    return "/home/gabs/dotfiles/usr/local/bin/wg-switch";
}

static int run_wait_quiet(char *const argv[]) {
    pid_t p = fork();
    if (p == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        execv(argv[0], argv);
        _exit(127);
    }
    int st = 0;
    if (p > 0 && waitpid(p, &st, 0) > 0 && WIFEXITED(st)) return WEXITSTATUS(st);
    return 1;
}

static void detect_active_wg(char *out, size_t sz) {
    out[0] = '\0';
    DIR *d = opendir("/sys/class/net");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[PATH_MAX];
        snprintf(p, sizeof(p), "/sys/class/net/%s/uevent", e->d_name);
        FILE *f = fopen(p, "r");
        if (!f) continue;
        char line[128];
        bool is_wg = false;
        while (fgets(line, sizeof(line), f)) {
            if (strcmp(line, "DEVTYPE=wireguard\n") == 0 || strcmp(line, "DEVTYPE=wireguard") == 0) {
                is_wg = true;
                break;
            }
        }
        fclose(f);
        if (is_wg) {
            snprintf(out, sz, "%.31s", e->d_name);
            break;
        }
    }
    closedir(d);
}

static void vpn_refresh_list(VpnState *s) {
    /* Preserve previously measured pings across list reloads */
    char prev_names[MAX_PROFS][32];
    int prev_ms[MAX_PROFS];
    int prev_n = s->nprof;
    for (int i = 0; i < prev_n; i++) {
        memcpy(prev_names[i], s->profs[i].name, sizeof(prev_names[i]));
        prev_ms[i] = s->profs[i].ping_ms;
    }

    s->nprof = 0;
    s->connected = false;
    s->active_name[0] = '\0';

    char cur_wg[32];
    detect_active_wg(cur_wg, sizeof(cur_wg));

    const char *idx_path = getenv("VPNPICK_INDEX");
    if (!idx_path || !idx_path[0]) idx_path = "/var/lib/wg-switch/profiles.tsv";

    FILE *fp = fopen(idx_path, "r");
    bool from_pipe = false;
    if (!fp) {
        char cmd[256];
        snprintf(cmd, sizeof(cmd), "%s list 2>/dev/null", wg_switch_bin());
        fp = popen(cmd, "r");
        from_pipe = true;
    }
    if (!fp) return;

    char line[384];
    while (fgets(line, sizeof(line), fp) && s->nprof < MAX_PROFS) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!line[0]) continue;

        char *f_name, *f_cc, *f_label, *f_ep;
        bool active = false;
        if (from_pipe) {
            char *f0 = line;
            f_name = strchr(f0, '\t'); if (!f_name) continue; *f_name++ = '\0';
            f_cc   = strchr(f_name, '\t'); if (!f_cc) continue; *f_cc++ = '\0';
            f_label = strchr(f_cc, '\t'); if (!f_label) continue; *f_label++ = '\0';
            f_ep   = strchr(f_label, '\t'); if (f_ep) *f_ep++ = '\0';
            active = (f0[0] == '1');
        } else {
            f_name = line;
            f_cc   = strchr(f_name, '\t'); if (!f_cc) continue; *f_cc++ = '\0';
            f_label = strchr(f_cc, '\t'); if (!f_label) continue; *f_label++ = '\0';
            f_ep   = strchr(f_label, '\t'); if (f_ep) *f_ep++ = '\0';
            active = (cur_wg[0] && strcmp(cur_wg, f_name) == 0);
        }

        VpnProf *p = &s->profs[s->nprof++];
        memset(p, 0, sizeof(*p));
        p->active = active;
        snprintf(p->name, sizeof(p->name), "%.31s", f_name);
        snprintf(p->cc, sizeof(p->cc), "%.7s", f_cc);
        snprintf(p->label, sizeof(p->label), "%.95s", f_label);
        if (f_ep) snprintf(p->endpoint, sizeof(p->endpoint), "%.63s", f_ep);

        if (p->active) {
            s->connected = true;
            snprintf(s->active_name, sizeof(s->active_name), "%s", p->name);
        }
        for (int j = 0; j < prev_n; j++) {
            if (strcmp(prev_names[j], p->name) == 0) {
                p->ping_ms = prev_ms[j];
                break;
            }
        }
    }
    if (from_pipe) pclose(fp);
    else fclose(fp);
}

static void *ping_worker(void *arg) {
    VpnState *s = (VpnState *)arg;
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "%s ping 2>/dev/null", wg_switch_bin());
    FILE *fp = popen(cmd, "r");

    if (fp) {
        char line[128];
        while (fgets(line, sizeof(line), fp)) {
            line[strcspn(line, "\r\n")] = '\0';
            char *tab = strchr(line, '\t');
            if (!tab) continue;
            *tab++ = '\0';
            int ms = atoi(tab);

            pthread_mutex_lock(&s->mu);
            bool found = false;
            for (int i = 0; i < s->nping; i++) {
                if (strcmp(s->ping_names[i], line) == 0) {
                    s->ping_results[i] = ms;
                    found = true;
                    break;
                }
            }
            if (!found && s->nping < MAX_PROFS) {
                snprintf(s->ping_names[s->nping], sizeof(s->ping_names[0]), "%.31s", line);
                s->ping_results[s->nping] = ms;
                s->nping++;
            }
            s->dirty_ping = true;
            pthread_mutex_unlock(&s->mu);
        }
        pclose(fp);
    }

    pthread_mutex_lock(&s->mu);
    s->probing = false;
    s->dirty_ping = true;
    pthread_mutex_unlock(&s->mu);
    return NULL;
}

static void start_ping(WlCard *card, VpnState *s) {
    if (s->nprof <= 0) return;
    pthread_mutex_lock(&s->mu);
    if (s->probing) { pthread_mutex_unlock(&s->mu); return; }
    s->probing = true;
    s->nping = 0;
    pthread_mutex_unlock(&s->mu);

    for (int i = 0; i < s->nprof; i++) {
        s->profs[i].ping_ms = 0;
        s->profs[i].ping_arrived_ms = 0.0;
    }
    s->best_arrived_ms = 0.0;

    card->tick_ms = 16;
    pthread_t tid;
    if (pthread_create(&tid, NULL, ping_worker, s) == 0) pthread_detach(tid);
    else {
        pthread_mutex_lock(&s->mu);
        s->probing = false;
        pthread_mutex_unlock(&s->mu);
    }
    wl_card_redraw(card);
}

typedef struct {
    VpnState *s;
    int action; /* 0 = up <name>, 1 = down, 2 = fastest, 3 = toggle */
    char target[32];
} VpnTask;

static void *vpn_action_worker(void *arg) {
    VpnTask *t = (VpnTask *)arg;
    const char *bin = wg_switch_bin();
    int rc = 1;
    if (t->action == 0) {
        char *av[] = { (char *)bin, "up", t->target, NULL };
        rc = run_wait_quiet(av);
    } else if (t->action == 1) {
        char *av[] = { (char *)bin, "down", NULL };
        rc = run_wait_quiet(av);
    } else if (t->action == 2) {
        char *av[] = { (char *)bin, "fastest", NULL };
        rc = run_wait_quiet(av);
    } else if (t->action == 3) {
        char *av[] = { (char *)bin, "toggle", NULL };
        rc = run_wait_quiet(av);
    }

    pthread_mutex_lock(&t->s->mu);
    t->s->busy = false;
    t->s->busy_target[0] = '\0';
    t->s->busy_label[0] = '\0';
    if (rc != 0) {
        snprintf(t->s->err_target, sizeof(t->s->err_target), "%s",
                 t->action == 2 ? "__fastest__" : t->target);
        snprintf(t->s->err_label, sizeof(t->s->err_label), "failed");
        t->s->err_until_ms = wl_now_ms() + 3500.0;
    }
    t->s->dirty_list = true;
    pthread_mutex_unlock(&t->s->mu);
    free(t);
    return NULL;
}

static void start_action(WlCard *card, VpnState *s, int action, const char *target, const char *lbl) {
    pthread_mutex_lock(&s->mu);
    if (s->busy) { pthread_mutex_unlock(&s->mu); return; }
    s->busy = true;
    snprintf(s->busy_target, sizeof(s->busy_target), "%s", target ? target : "");
    snprintf(s->busy_label, sizeof(s->busy_label), "%s", lbl ? lbl : "");
    s->err_target[0] = '\0';
    pthread_mutex_unlock(&s->mu);

    VpnTask *t = calloc(1, sizeof(VpnTask));
    t->s = s;
    t->action = action;
    if (target) snprintf(t->target, sizeof(t->target), "%.31s", target);

    card->tick_ms = 200;
    pthread_t tid;
    if (pthread_create(&tid, NULL, vpn_action_worker, t) == 0) pthread_detach(tid);
    else {
        free(t);
        pthread_mutex_lock(&s->mu);
        s->busy = false;
        pthread_mutex_unlock(&s->mu);
    }
    wl_card_redraw(card);
}

static void sync_size(WlCard *card, VpnState *s) {
    double bh = 0.0;
    if (s->nprof == 0) {
        bh = 48.0;
    } else {
        /* Fastest row + divider + server rows */
        bh = (ROW_H + 2.0) + 12.0 + s->nprof * (ROW_H + 2.0);
    }

    s->content_h = bh;
    s->body_y = PAD_TOP + HDR_H + 4.0;
    double ideal_h = s->body_y + bh + PAD_BOT;
    double card_h = ideal_h > MAX_CARD_H ? MAX_CARD_H : ideal_h;
    s->body_h = card_h - s->body_y - PAD_BOT;
    s->max_scroll = (s->content_h > s->body_h) ? (s->content_h - s->body_h) : 0.0;
    if (s->scroll_y > s->max_scroll) s->scroll_y = s->max_scroll;
    if (s->scroll_y < 0.0) s->scroll_y = 0.0;

    int tot = s->nprof > 0 ? (s->nprof + 1) : 0;
    if (s->kb_idx >= tot) s->kb_idx = tot - 1;
    wl_card_set_size(card, CARD_W, card_h);
}

static void cb_before_loop(WlCard *card, void *ud) {
    VpnState *s = (VpnState *)ud;
    vpn_refresh_list(s);
    sync_size(card, s);
    if (!card->bench_mode && s->nprof > 0) {
        start_ping(card, s);
    }
}

static void cb_tick(WlCard *card, void *ud) {
    VpnState *s = (VpnState *)ud;
    bool d_list = false, d_ping = false, busy = false, probing = false, has_err = false;
    double now = wl_now_ms();

    pthread_mutex_lock(&s->mu);
    d_list = s->dirty_list;
    s->dirty_list = false;
    d_ping = s->dirty_ping;
    s->dirty_ping = false;
    if (d_ping) {
        for (int i = 0; i < s->nping; i++) {
            for (int j = 0; j < s->nprof; j++) {
                if (strcmp(s->profs[j].name, s->ping_names[i]) == 0) {
                    if (s->profs[j].ping_ms == 0 && s->ping_results[i] != 0) {
                        s->profs[j].ping_arrived_ms = now;
                        if (s->ping_results[i] > 0 && s->best_arrived_ms <= 0.0) {
                            s->best_arrived_ms = now;
                        }
                    }
                    s->profs[j].ping_ms = s->ping_results[i];
                    break;
                }
            }
        }
    }
    if (s->err_target[0] && now >= s->err_until_ms) {
        s->err_target[0] = '\0';
        d_ping = true;
    }
    busy = s->busy;
    probing = s->probing;
    has_err = (s->err_target[0] != '\0');
    pthread_mutex_unlock(&s->mu);

    bool fading = false;
    if (s->best_arrived_ms > 0.0 && (now - s->best_arrived_ms) < PING_FADE_MS) fading = true;
    for (int i = 0; i < s->nprof; i++) {
        if (s->profs[i].ping_arrived_ms > 0.0 && (now - s->profs[i].ping_arrived_ms) < PING_FADE_MS) {
            fading = true;
            break;
        }
    }

    if (d_list) {
        vpn_refresh_list(s);
        sync_size(card, s);
        wl_card_redraw(card);
    } else if (d_ping || fading) {
        wl_card_redraw(card);
    }

    if (fading) card->tick_ms = 16;
    else if (probing) card->tick_ms = 30;
    else if (busy || has_err) card->tick_ms = 160;
    else card->tick_ms = 0;
}

static double ping_fade_alpha(double now, double arrived_ms) {
    if (arrived_ms <= 0.0) return 1.0;
    double u = (now - arrived_ms) / PING_FADE_MS;
    if (u <= 0.0) return 0.0;
    if (u >= 1.0) return 1.0;
    double inv = 1.0 - u;
    return 1.0 - inv * inv; /* smooth ease-out */
}

static int best_ping_ms(const VpnState *s) {
    int best = 0;
    for (int i = 0; i < s->nprof; i++) {
        int m = s->profs[i].ping_ms;
        if (m > 0 && (best == 0 || m < best)) best = m;
    }
    return best;
}

static void cb_draw(WlCard *card, cairo_t *cr, void *ud) {
    VpnState *s = (VpnState *)ud;
    const WlTheme *t = &card->theme;
    double x = PAD_X, w = card->card_w - 2.0 * PAD_X;
    double hy = PAD_TOP + HDR_H * 0.5 - 2.0;

    bool busy = false, probing = false;
    char btgt[32], blbl[32], etgt[32], elbl[48];
    pthread_mutex_lock(&s->mu);
    busy = s->busy;
    probing = s->probing;
    snprintf(btgt, sizeof(btgt), "%s", s->busy_target);
    snprintf(blbl, sizeof(blbl), "%s", s->busy_label);
    snprintf(etgt, sizeof(etgt), "%s", s->err_target);
    snprintf(elbl, sizeof(elbl), "%s", s->err_label);
    pthread_mutex_unlock(&s->mu);

    wl_draw_text(card, cr, "VPN", x + 2.0, hy, 13.0, true, t->fg_bright, WL_ALIGN_LEFT);

    if (s->nprof > 0) {
        s->sw_x = x + w - 28.0;
        s->sw_y = hy - 7.5;
        wl_draw_switch(card, cr, s->sw_x, s->sw_y, s->connected, s->hov_switch);

        s->ref_x = s->sw_x - BTN_SZ - 8.0;
        s->ref_y = hy - BTN_SZ * 0.5;
        wl_draw_icon_btn(card, cr, "󰑐", s->ref_x, s->ref_y, BTN_SZ, 13.5, s->hov_ref, false);
        if (probing && !s->hov_ref) {
            wl_draw_icon(card, cr, "󰑐", s->ref_x + BTN_SZ * 0.5, s->ref_y + BTN_SZ * 0.5, 13.5, false, t->fg_bright);
        }
    } else {
        s->sw_x = s->sw_y = s->ref_x = s->ref_y = -1e6;
    }

    cairo_save(cr);
    cairo_rectangle(cr, 1.0, s->body_y - 2.0, card->card_w - 2.0, s->body_h + 4.0);
    cairo_clip(cr);

    double y = s->body_y - s->scroll_y;
    s->fast_y = -1e6;

    if (s->nprof == 0) {
        wl_draw_text(card, cr, "No WireGuard configs", x + 4.0, y + 12.0, 12.0, false, t->fg, WL_ALIGN_LEFT);
        wl_draw_text(card, cr, "sudo wg-switch import ~/Downloads/*.conf", x + 4.0, y + 32.0, 10.0, false, t->muted, WL_ALIGN_LEFT);
    } else {
        /* Fastest row */
        s->fast_y = y;
        bool fhot = (s->hov_row == 0 || s->kb_idx == 0);
        wl_draw_row_bg(card, cr, x, y, w, ROW_H, fhot);
        double fcy = y + ROW_H * 0.5;
        wl_draw_icon(card, cr, "󱐋", x + 13.0, fcy, 13.0, false, fhot ? t->fg_bright : t->muted);
        wl_draw_text(card, cr, "Fastest", x + 28.0, fcy, 12.0, true, fhot ? t->fg_bright : t->fg, WL_ALIGN_LEFT);

        double now_draw = wl_now_ms();
        if (busy && strcmp(btgt, "__fastest__") == 0) {
            wl_draw_text(card, cr, blbl, x + w - 10.0, fcy, 10.5, false, t->muted, WL_ALIGN_RIGHT);
        } else if (etgt[0] && strcmp(etgt, "__fastest__") == 0) {
            wl_draw_text(card, cr, elbl, x + w - 10.0, fcy, 10.5, false, t->warn, WL_ALIGN_RIGHT);
        } else {
            int bms = best_ping_ms(s);
            if (bms > 0) {
                char mbuf[24];
                snprintf(mbuf, sizeof(mbuf), "%d ms", bms);
                WlColor mc = t->muted;
                mc.a *= ping_fade_alpha(now_draw, s->best_arrived_ms);
                wl_draw_text(card, cr, mbuf, x + w - 10.0, fcy, 10.5, false, mc, WL_ALIGN_RIGHT);
            }
        }
        y += ROW_H + 2.0;

        y += 5.0;
        wl_draw_divider(card, cr, x, y, w);
        y += 7.0;

        /* Server rows */
        for (int i = 0; i < s->nprof; i++) {
            s->prof_y[i] = y;
            VpnProf *p = &s->profs[i];
            bool hot = (s->hov_row == i + 1 || s->kb_idx == i + 1);
            wl_draw_row_bg(card, cr, x, y, w, ROW_H, hot);
            double cy = y + ROW_H * 0.5;

            wl_draw_status_dot(card, cr, x + 12.0, cy, p->active);
            wl_draw_text(card, cr, p->cc, x + 24.0, cy, 11.0, true,
                         (p->active || hot) ? t->fg_bright : t->muted, WL_ALIGN_LEFT);

            double label_x = x + 48.0;
            double right_res = 64.0;
            if (busy && strcmp(btgt, p->name) == 0) right_res = 92.0;
            wl_draw_text_ellipsis(card, cr, p->label, label_x, cy,
                                  w - (label_x - x) - right_res, 12.0, p->active,
                                  (p->active || hot) ? t->fg_bright : t->fg);

            if (busy && strcmp(btgt, p->name) == 0) {
                wl_draw_text(card, cr, blbl, x + w - 10.0, cy, 10.5, false, t->muted, WL_ALIGN_RIGHT);
            } else if (etgt[0] && strcmp(etgt, p->name) == 0) {
                wl_draw_text(card, cr, elbl, x + w - 10.0, cy, 10.5, false, t->warn, WL_ALIGN_RIGHT);
            } else if (p->ping_ms > 0) {
                char mbuf[24];
                snprintf(mbuf, sizeof(mbuf), "%d ms", p->ping_ms);
                WlColor mc = p->active ? t->fg : t->muted;
                mc.a *= ping_fade_alpha(now_draw, p->ping_arrived_ms);
                wl_draw_text(card, cr, mbuf, x + w - 10.0, cy, 10.5, false, mc, WL_ALIGN_RIGHT);
            } else if (p->ping_ms < 0) {
                WlColor mc = t->muted;
                mc.a *= ping_fade_alpha(now_draw, p->ping_arrived_ms);
                wl_draw_text(card, cr, "—", x + w - 10.0, cy, 10.5, false, mc, WL_ALIGN_RIGHT);
            }
            y += ROW_H + 2.0;
        }
    }

    cairo_restore(cr);
    wl_draw_scrollbar(card, cr, card->card_w - 6.0, s->body_y, s->body_h, s->scroll_y, s->max_scroll);
}

static bool hit(double cx, double cy, double x, double y, double w, double h) {
    return cx >= x && cx <= x + w && cy >= y && cy <= y + h;
}

static bool cb_motion(WlCard *card, double cx, double cy, void *ud) {
    VpnState *s = (VpnState *)ud;
    int orow = s->hov_row;
    bool osw = s->hov_switch, oref = s->hov_ref;

    s->hov_row = -1;
    s->hov_switch = (s->nprof > 0 && hit(cx, cy, s->sw_x - 3, s->sw_y - 4, 34, 23));
    s->hov_ref = (s->nprof > 0 && hit(cx, cy, s->ref_x, s->ref_y, BTN_SZ, BTN_SZ));

    if (s->nprof > 0 && cy >= s->body_y && cy <= s->body_y + s->body_h &&
        cx >= PAD_X && cx <= card->card_w - PAD_X) {
        if (cy >= s->fast_y && cy <= s->fast_y + ROW_H) {
            s->hov_row = 0;
        } else {
            for (int i = 0; i < s->nprof; i++) {
                if (cy >= s->prof_y[i] && cy <= s->prof_y[i] + ROW_H) {
                    s->hov_row = i + 1;
                    break;
                }
            }
        }
    }

    if (s->hov_row >= 0) s->kb_idx = -1;
    if (orow != s->hov_row || osw != s->hov_switch || oref != s->hov_ref) {
        wl_card_redraw(card);
    }
    return s->hov_row >= 0 || s->hov_switch || s->hov_ref;
}

static void activate_row(WlCard *card, VpnState *s, int row) {
    if (s->nprof <= 0) return;
    if (row == 0) {
        start_action(card, s, 2, "__fastest__", "probing…");
    } else if (row >= 1 && row <= s->nprof) {
        VpnProf *p = &s->profs[row - 1];
        if (p->active) {
            start_action(card, s, 1, p->name, "disconnecting…");
        } else {
            start_action(card, s, 0, p->name, "connecting…");
        }
    }
}

static void cb_click(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    (void)cx; (void)cy;
    VpnState *s = (VpnState *)ud;
    if (btn != BTN_LEFT) return;

    if (s->hov_switch) {
        if (s->nprof <= 0) return;
        if (s->connected) {
            start_action(card, s, 1, s->active_name, "disconnecting…");
        } else {
            start_action(card, s, 3, "__fastest__", "connecting…");
        }
        return;
    }
    if (s->hov_ref) {
        start_ping(card, s);
        return;
    }
    if (s->hov_row >= 0) {
        activate_row(card, s, s->hov_row);
    }
}

static void cb_scroll(WlCard *card, double cx, double cy, double dy, void *ud) {
    (void)cx; (void)cy;
    VpnState *s = (VpnState *)ud;
    if (s->max_scroll <= 0.5) return;
    s->scroll_y = fmax(0.0, fmin(s->max_scroll, s->scroll_y + dy * 2.5));
    wl_card_redraw(card);
}

static void cb_key(WlCard *card, xkb_keysym_t sym, const char *utf8, bool ctrl, bool shift, void *ud) {
    (void)utf8; (void)ctrl; (void)shift;
    VpnState *s = (VpnState *)ud;
    int tot = s->nprof > 0 ? (s->nprof + 1) : 0;
    switch (sym) {
        case XKB_KEY_Escape:
        case XKB_KEY_q:
            wl_card_quit(card);
            return;
        case XKB_KEY_r:
            start_ping(card, s);
            return;
        case XKB_KEY_Down:
        case XKB_KEY_j:
            if (tot > 0) {
                s->kb_idx = (s->kb_idx + 1) % tot;
                s->hov_row = -1;
                wl_card_redraw(card);
            }
            return;
        case XKB_KEY_Up:
        case XKB_KEY_k:
            if (tot > 0) {
                s->kb_idx = (s->kb_idx <= 0) ? (tot - 1) : (s->kb_idx - 1);
                s->hov_row = -1;
                wl_card_redraw(card);
            }
            return;
        case XKB_KEY_Return:
        case XKB_KEY_KP_Enter:
        case XKB_KEY_space:
            if (s->kb_idx >= 0 && s->kb_idx < tot) activate_row(card, s, s->kb_idx);
            return;
        default:
            break;
    }
}

int main(int argc, char **argv) {
    double t0 = wl_now_ms();
    bool bench = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--bench") == 0) bench = true;
    }

    VpnState s;
    memset(&s, 0, sizeof(s));
    pthread_mutex_init(&s.mu, NULL);
    s.kb_idx = -1;
    s.hov_row = -1;

    WlCard card;
    memset(&card, 0, sizeof(card));
    card.app_name   = "vpnpick";
    card.mode_tag   = "compact";
    card.anchor     = WL_ANCHOR_TOP_CURSOR;
    card.top_offset = 32.0;
    card.card_w     = CARD_W;
    card.card_h     = 110.0;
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
