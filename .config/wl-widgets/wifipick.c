/*
 * wifipick — Pure-Wayland iwd Wi-Fi popover & full network manager built on wl_card.h
 *
 * Compact mode (left-click): pill-anchored popover — radio toggle, scan, expand, wired status + top 5 networks.
 * Full mode (--full / Tab):  centered modal — live scan, available + hidden SSID + saved networks (2-step x forget).
 * Enterprise 802.1X (eduroam): inline PEAP-MSCHAPv2 / TTLS-PAP / TTLS-MSCHAPv2 provisioning via pkexec -> /var/lib/iwd/.
 * Stale saved-password recovery, UTF-8 + Ctrl+V paste + show/hide eye, 0 MB idle.
 */

#include "wl_card.h"
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <pthread.h>
#include <sys/wait.h>

#define COMPACT_W  324.0
#define FULL_W     436.0
#define PAD_X      16.0
#define PAD_TOP    14.0
#define PAD_BOT    12.0
#define HDR_H      26.0
#define ROW_H      32.0
#define BTN_SZ     24.0
#define MAX_CARD_H 580.0
#define MAX_NETS   24

typedef enum {
    PROMPT_NONE = 0,
    PROMPT_PSK,
    PROMPT_EAP,    /* 802.1X / eduroam */
    PROMPT_HIDDEN, /* hidden SSID + optional passphrase */
} PromptKind;

typedef struct {
    char ssid[96];
    char security[24];
    int bars;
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

    /* Wired / USB tether status (pure getifaddrs, 0 popen) */
    char wired_if[32];
    char wired_ip[48];

    WifiNet nets[MAX_NETS];
    int nnets;
    char known[MAX_NETS][96];
    int nknown;

    /* Inline prompts */
    PromptKind prompt;
    char target_ssid[96];
    bool show_pass;

    /* Multi-field inputs (PSK uses field 0; Hidden uses 0=ssid, 1=pass; EAP uses 0=identity, 1=pass, 2=ca) */
    int eap_method; /* 0=PEAP/MSCHAPV2, 1=TTLS/PAP, 2=TTLS/MSCHAPV2 */
    int field_focus;
    char fbuf[3][192];
    size_t flen[3];
    double field_y[3];
    double method_y;
    bool hov_method;

    pthread_mutex_t mu;
    char busy_ssid[96];
    char busy_label[32];
    char err_ssid[96];
    char err_label[48];
    bool err_retry_psk;
    double err_until_ms;
    bool dirty_from_worker;

    /* Layout & scrolling */
    double body_y, body_h, content_h, scroll_y, max_scroll;
    double net_y[MAX_NETS];
    double hidden_row_y;
    double known_y[MAX_NETS];
    double sw_x, sw_y, mode_x, mode_y, scan_x, scan_y, eye_x, eye_y;
    double submit_x, submit_y, submit_w, submit_h;

    /* Interaction */
    int kb_idx;
    int hov_net, hov_known, hov_forget, confirm_forget;
    bool hov_hidden, hov_switch, hov_mode, hov_scan, hov_eye, hov_submit;
} WifiState;

static const char *EAP_LABELS[3] = { "PEAP · MSCHAPv2", "TTLS · PAP", "TTLS · MSCHAPv2" };

static void strip_ansi(char *s) {
    char *r = s, *w = s;
    while (*r) {
        if (*r == '\033' && r[1] == '[') {
            r += 2;
            while (*r && !((*r >= 'A' && *r <= 'Z') || (*r >= 'a' && *r <= 'z'))) r++;
            if (*r) r++;
        } else *w++ = *r++;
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
    for (int i = 0; i < s->nknown; i++) if (strcmp(s->known[i], ssid) == 0) return true;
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

static void detect_wired(WifiState *s) {
    s->wired_if[0] = '\0';
    s->wired_ip[0] = '\0';
    struct ifaddrs *ifa = NULL;
    if (getifaddrs(&ifa) != 0 || !ifa) return;
    for (struct ifaddrs *p = ifa; p; p = p->ifa_next) {
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
        if (!(p->ifa_flags & IFF_UP) || (p->ifa_flags & IFF_LOOPBACK)) continue;
        if (strcmp(p->ifa_name, s->dev) == 0) continue;
        if (strncmp(p->ifa_name, "docker", 6) == 0 || strncmp(p->ifa_name, "br-", 3) == 0 ||
            strncmp(p->ifa_name, "veth", 4) == 0 || strncmp(p->ifa_name, "virbr", 5) == 0) continue;
        struct sockaddr_in *sin = (struct sockaddr_in *)p->ifa_addr;
        char ipb[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, &sin->sin_addr, ipb, sizeof(ipb))) {
            snprintf(s->wired_if, sizeof(s->wired_if), "%.31s", p->ifa_name);
            snprintf(s->wired_ip, sizeof(s->wired_ip), "%.47s", ipb);
            break;
        }
    }
    freeifaddrs(ifa);
}

static bool read_wifi_powered(const char *dev) {
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "/sys/class/net/%s/flags", dev);
    FILE *f = fopen(p, "r");
    if (f) {
        unsigned int flags = 0;
        bool ok = (fscanf(f, "%x", &flags) == 1);
        fclose(f);
        if (ok) return (flags & 0x1) != 0;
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
    } else if (p > 0) waitpid(p, NULL, 0);
    s->powered = on;
}

/* iwd .8021x filename encoding: pure [A-Za-z0-9_- ] stays literal; otherwise "=<hex>" */
static void iwd_encode_ssid(const char *ssid, char *out, size_t sz) {
    bool plain = true;
    for (const char *p = ssid; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '-' || c == '_' || c == ' ')) { plain = false; break; }
    }
    if (plain) {
        snprintf(out, sz, "%s", ssid);
        return;
    }
    size_t pos = 0;
    if (pos + 1 < sz) out[pos++] = '=';
    for (const char *p = ssid; *p && pos + 2 < sz; p++) {
        snprintf(out + pos, sz - pos, "%02x", (unsigned char)*p);
        pos += 2;
    }
    out[pos] = '\0';
}

static void wifi_refresh(WifiState *s) {
    s->state[0] = '\0'; s->ip[0] = '\0'; s->connected_ssid[0] = '\0';
    s->scanning = false; s->nnets = 0; s->nknown = 0;
    s->powered = read_wifi_powered(s->dev);
    detect_wired(s);

    char cmd[256], line[512];
    if (s->powered) {
        snprintf(cmd, sizeof(cmd), "iwctl station %s show 2>/dev/null", s->dev);
        FILE *fp = popen(cmd, "r");
        if (fp) {
            while (fgets(line, sizeof(line), fp)) {
                strip_ansi(line);
                char *v = NULL;
                if ((v = strstr(line, "Scanning")))               { v += 8;  trim_ws(v); s->scanning = (strcmp(v, "yes") == 0); }
                else if ((v = strstr(line, "State")))             { v += 5;  trim_ws(v); snprintf(s->state, sizeof(s->state), "%s", v); }
                else if ((v = strstr(line, "Connected network"))) { v += 17; trim_ws(v); snprintf(s->connected_ssid, sizeof(s->connected_ssid), "%s", v); }
                else if ((v = strstr(line, "IPv4 address")))      { v += 12; trim_ws(v); snprintf(s->ip, sizeof(s->ip), "%s", v); }
            }
            pclose(fp);
        }
    }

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
            if (line[0] && s->nknown < MAX_NETS) snprintf(s->known[s->nknown++], 96, "%.95s", line);
        }
        pclose(fp);
    }

    if (!s->powered) return;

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

            char *sig_end = p + len, *sig_start = sig_end;
            while (sig_start > p && !isspace((unsigned char)sig_start[-1])) sig_start--;
            int rssi = atoi(sig_start);
            int bars = (rssi >= -5500) ? 4 : (rssi >= -6700 ? 3 : (rssi >= -7800 ? 2 : 1));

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
    } else if (p > 0) waitpid(p, NULL, WNOHANG);
    s->scanning = true;
}

typedef struct {
    WifiState *s;
    char dev[32];
    char ssid[96];
    char pass[192];
    char ident[192];
    char cacert[192];
    int eap_method;
    int action; /* 0=connect, 1=disconnect, 2=forget, 3=hidden, 4=eap-provision+connect */
    bool was_known_psk;
} WifiTask;

static int run_wait(char *const argv[]) {
    pid_t p = fork();
    if (p == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        execvp(argv[0], argv);
        _exit(127);
    }
    int st = 0;
    if (p > 0 && waitpid(p, &st, 0) > 0 && WIFEXITED(st)) return WEXITSTATUS(st);
    return 1;
}

static void *wifi_worker(void *arg) {
    WifiTask *t = (WifiTask *)arg;
    int rc = 1;
    if (t->action == 0) {
        if (t->pass[0]) {
            char *av[] = { "iwctl", "--passphrase", t->pass, "station", t->dev, "connect", t->ssid, NULL };
            rc = run_wait(av);
        } else {
            char *av[] = { "iwctl", "station", t->dev, "connect", t->ssid, NULL };
            rc = run_wait(av);
        }
    } else if (t->action == 1) {
        char *av[] = { "iwctl", "station", t->dev, "disconnect", NULL };
        rc = run_wait(av);
    } else if (t->action == 2) {
        char *av[] = { "iwctl", "known-networks", t->ssid, "forget", NULL };
        rc = run_wait(av);
    } else if (t->action == 3) {
        if (t->pass[0]) {
            char *av[] = { "iwctl", "--passphrase", t->pass, "station", t->dev, "connect-hidden", t->ssid, NULL };
            rc = run_wait(av);
        } else {
            char *av[] = { "iwctl", "station", t->dev, "connect-hidden", t->ssid, NULL };
            rc = run_wait(av);
        }
    } else if (t->action == 4) {
        /* Write /var/lib/iwd/<encoded>.8021x cleanly via pkexec + install -m 600 */
        char enc[224];
        iwd_encode_ssid(t->ssid, enc, sizeof(enc));
        char dst[300];
        snprintf(dst, sizeof(dst), "/var/lib/iwd/%s.8021x", enc);

        char tmpf[] = "/tmp/iwd8021x-XXXXXX";
        int fd = mkstemp(tmpf);
        if (fd >= 0) {
            fchmod(fd, 0600);
            FILE *f = fdopen(fd, "w");
            if (f) {
                const char *at = strchr(t->ident, '@');
                fprintf(f, "[Security]\n");
                if (t->eap_method == 0) {
                    fprintf(f, "EAP-Method=PEAP\n");
                    fprintf(f, "EAP-Identity=%s%s\n", at ? "anonymous" : t->ident, at ? at : "");
                    fprintf(f, "EAP-PEAP-Phase2-Method=MSCHAPV2\n");
                    fprintf(f, "EAP-PEAP-Phase2-Identity=%s\n", t->ident);
                    fprintf(f, "EAP-PEAP-Phase2-Password=%s\n", t->pass);
                    if (t->cacert[0]) fprintf(f, "EAP-PEAP-CACert=%s\n", t->cacert);
                } else {
                    fprintf(f, "EAP-Method=TTLS\n");
                    fprintf(f, "EAP-Identity=%s%s\n", at ? "anonymous" : t->ident, at ? at : "");
                    fprintf(f, "EAP-TTLS-Phase2-Method=%s\n", (t->eap_method == 1) ? "Tunneled-PAP" : "Tunneled-MSCHAPV2");
                    fprintf(f, "EAP-TTLS-Phase2-Identity=%s\n", t->ident);
                    fprintf(f, "EAP-TTLS-Phase2-Password=%s\n", t->pass);
                    if (t->cacert[0]) fprintf(f, "EAP-TTLS-CACert=%s\n", t->cacert);
                }
                fprintf(f, "\n[Settings]\nAutoConnect=true\n");
                fclose(f);

                char *inst[] = { "pkexec", "install", "-Dm600", tmpf, dst, NULL };
                if (run_wait(inst) == 0) {
                    struct timespec ts = { .tv_sec = 0, .tv_nsec = 350000000L };
                    nanosleep(&ts, NULL);
                    char *conn[] = { "iwctl", "station", t->dev, "connect", t->ssid, NULL };
                    rc = run_wait(conn);
                }
            } else close(fd);
            unlink(tmpf);
        }
    }

    explicit_bzero(t->pass, sizeof(t->pass));
    pthread_mutex_lock(&t->s->mu);
    t->s->busy_ssid[0] = '\0';
    t->s->busy_label[0] = '\0';
    if (rc != 0 && (t->action == 0 || t->action == 3 || t->action == 4)) {
        snprintf(t->s->err_ssid, sizeof(t->s->err_ssid), "%s", t->ssid);
        if (t->action == 0 && t->was_known_psk && !t->pass[0]) {
            snprintf(t->s->err_label, sizeof(t->s->err_label), "auth failed · retry");
            t->s->err_retry_psk = true;
        } else {
            snprintf(t->s->err_label, sizeof(t->s->err_label), "%s", (t->action == 4) ? "802.1X failed" : "failed");
            t->s->err_retry_psk = false;
        }
        t->s->err_until_ms = wl_now_ms() + 4500.0;
    }
    t->s->dirty_from_worker = true;
    pthread_mutex_unlock(&t->s->mu);
    free(t);
    return NULL;
}

static void start_wifi_task(WlCard *card, WifiState *s, const char *ssid, const char *pass,
                            const char *ident, const char *ca, int eap_m, int action,
                            bool was_known_psk, const char *lbl) {
    pthread_mutex_lock(&s->mu);
    if (s->busy_ssid[0]) { pthread_mutex_unlock(&s->mu); return; }
    snprintf(s->busy_ssid, sizeof(s->busy_ssid), "%s", ssid);
    snprintf(s->busy_label, sizeof(s->busy_label), "%s", lbl);
    s->err_ssid[0] = '\0';
    s->err_retry_psk = false;
    pthread_mutex_unlock(&s->mu);

    WifiTask *t = calloc(1, sizeof(WifiTask));
    t->s = s;
    snprintf(t->dev, sizeof(t->dev), "%s", s->dev);
    snprintf(t->ssid, sizeof(t->ssid), "%s", ssid);
    if (pass)  snprintf(t->pass, sizeof(t->pass), "%s", pass);
    if (ident) snprintf(t->ident, sizeof(t->ident), "%s", ident);
    if (ca)    snprintf(t->cacert, sizeof(t->cacert), "%s", ca);
    t->eap_method = eap_m;
    t->action = action;
    t->was_known_psk = was_known_psk;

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
    if (!s->powered || s->prompt != PROMPT_NONE) return 0;
    return vis_nets(s) + (s->full ? (1 + s->nknown) : 0);
}

static void sync_size(WlCard *card, WifiState *s) {
    bool want_center = s->full || s->prompt == PROMPT_EAP || s->prompt == PROMPT_HIDDEN;
    card->anchor = want_center ? WL_ANCHOR_CENTER : WL_ANCHOR_TOP_CURSOR;
    double w = want_center ? FULL_W : COMPACT_W;
    double bh = 0.0;

    if (s->prompt == PROMPT_PSK) {
        bh = 68.0;
    } else if (s->prompt == PROMPT_HIDDEN) {
        bh = 152.0;
    } else if (s->prompt == PROMPT_EAP) {
        bh = 236.0;
    } else {
        if (s->wired_if[0]) bh += 30.0;
        if (!s->powered) {
            bh += 28.0;
        } else {
            int nn = vis_nets(s);
            if (nn == 0) nn = 1;
            bh += nn * (ROW_H + 2.0);
            if (s->full) {
                bh += ROW_H + 2.0; /* + Hidden network */
                bh += 20.0 + 24.0;
                int nk = s->nknown > 0 ? s->nknown : 1;
                bh += nk * (ROW_H + 2.0);
            }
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
    if (s->full && s->powered) { trigger_scan(s); card->tick_ms = 1800; }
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
    if (s->err_ssid[0] && now >= s->err_until_ms) { s->err_ssid[0] = '\0'; s->err_retry_psk = false; dirty = true; }
    has_err = (s->err_ssid[0] != '\0');
    pthread_mutex_unlock(&s->mu);

    if (dirty || s->scanning) { wifi_refresh(s); sync_size(card, s); wl_card_redraw(card); }
    if (!busy && !s->scanning && !has_err) card->tick_ms = 0;
    else if (!busy && s->scanning) card->tick_ms = 1800;
    else card->tick_ms = 400;
}

static void draw_input_field(WlCard *card, cairo_t *cr, WifiState *s, int fidx,
                             const char *placeholder, bool secret, double x, double y, double w) {
    const WlTheme *t = &card->theme;
    bool focused = (s->field_focus == fidx);
    s->field_y[fidx] = y;

    wl_rounded_rect(cr, x + 0.5, y + 0.5, w - 1.0, 32.0, t->inner_radius);
    wl_set_color(cr, t->bg);
    cairo_fill_preserve(cr);
    wl_set_color(cr, focused ? t->fg : t->border);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    wl_draw_icon(card, cr, "❯", x + 13.0, y + 16.0, 11.5, true, focused ? t->fg_bright : t->muted);

    char shown[192];
    if (s->flen[fidx] == 0) {
        shown[0] = '\0';
    } else if (!secret || s->show_pass) {
        snprintf(shown, sizeof(shown), "%s", s->fbuf[fidx]);
    } else {
        size_t nc = 0;
        for (size_t i = 0; i < s->flen[fidx]; i++) if (((unsigned char)s->fbuf[fidx][i] & 0xc0) != 0x80) nc++;
        if (nc > 44) nc = 44;
        size_t pos = 0;
        for (size_t i = 0; i < nc && pos + 3 < sizeof(shown); i++) { memcpy(shown + pos, "•", 3); pos += 3; }
        shown[pos] = '\0';
    }

    double max_tw = w - (secret ? 60.0 : 34.0);
    double adv = 0.0;
    if (s->flen[fidx] > 0) {
        cairo_save(cr);
        cairo_rectangle(cr, x + 24.0, y + 2.0, max_tw, 28.0);
        cairo_clip(cr);
        adv = wl_draw_text(card, cr, shown, x + 24.0, y + 16.0, 12.0, false, t->fg_bright, WL_ALIGN_LEFT);
        cairo_restore(cr);
    } else {
        wl_draw_text(card, cr, placeholder, x + 24.0, y + 16.0, 11.5, false, t->muted, WL_ALIGN_LEFT);
    }

    if (focused) {
        double cx = x + 24.0 + (adv > max_tw ? max_tw : adv) + 1.5;
        wl_set_color(cr, t->fg_bright);
        cairo_rectangle(cr, floor(cx), floor(y + 9.0), 1.5, 14.0);
        cairo_fill(cr);
    }

    if (secret) {
        s->eye_x = x + w - 28.0; s->eye_y = y + 4.0;
        wl_draw_icon_btn(card, cr, s->show_pass ? "󰈉" : "󰈈", s->eye_x, s->eye_y, BTN_SZ, 13.0, s->hov_eye, s->show_pass);
    }
}

static void cb_draw(WlCard *card, cairo_t *cr, void *ud) {
    WifiState *s = (WifiState *)ud;
    const WlTheme *t = &card->theme;
    double x = PAD_X, w = card->card_w - 2.0 * PAD_X;
    double hy = PAD_TOP + HDR_H * 0.5 - 2.0;

    char bssid[96], blbl[32], essid[96], elbl[48];
    pthread_mutex_lock(&s->mu);
    snprintf(bssid, sizeof(bssid), "%s", s->busy_ssid);
    snprintf(blbl, sizeof(blbl), "%s", s->busy_label);
    snprintf(essid, sizeof(essid), "%s", s->err_ssid);
    snprintf(elbl, sizeof(elbl), "%s", s->err_label);
    pthread_mutex_unlock(&s->mu);

    wl_draw_text(card, cr, "Wi-Fi", x + 2.0, hy, 13.0, true, t->fg_bright, WL_ALIGN_LEFT);

    s->sw_x = x + w - 28.0; s->sw_y = hy - 7.5;
    wl_draw_switch(card, cr, s->sw_x, s->sw_y, s->powered, s->hov_switch);

    s->mode_x = s->sw_x - BTN_SZ - 8.0; s->mode_y = hy - BTN_SZ * 0.5;
    wl_draw_icon_btn(card, cr, s->full ? "󰊔" : "󰊓", s->mode_x, s->mode_y, BTN_SZ, 12.5, s->hov_mode, false);

    s->scan_x = s->mode_x - BTN_SZ - 2.0; s->scan_y = hy - BTN_SZ * 0.5;
    if (s->powered && s->prompt == PROMPT_NONE) {
        wl_draw_icon_btn(card, cr, "󰑐", s->scan_x, s->scan_y, BTN_SZ, 13.5, s->hov_scan, false);
        if (s->scanning && !s->hov_scan) {
            wl_draw_icon(card, cr, "󰑐", s->scan_x + BTN_SZ * 0.5, s->scan_y + BTN_SZ * 0.5, 13.5, false, t->fg_bright);
        }
    }

    cairo_save(cr);
    cairo_rectangle(cr, 1.0, s->body_y - 2.0, card->card_w - 2.0, s->body_h + 4.0);
    cairo_clip(cr);

    double y = s->body_y - s->scroll_y;
    s->eye_x = s->eye_y = s->submit_x = s->submit_y = s->method_y = s->hidden_row_y = -1e6;

    if (s->prompt == PROMPT_PSK) {
        char pr[128];
        snprintf(pr, sizeof(pr), "Password for %s", s->target_ssid);
        wl_draw_text_ellipsis(card, cr, pr, x + 2.0, y + 10.0, w - 4.0, 12.0, true, t->fg_bright);
        y += 26.0;
        draw_input_field(card, cr, s, 0, "Passphrase", true, x, y, w);
    } else if (s->prompt == PROMPT_HIDDEN) {
        wl_draw_text(card, cr, "Connect to hidden network", x + 2.0, y + 10.0, 12.0, true, t->fg_bright, WL_ALIGN_LEFT);
        y += 26.0;
        draw_input_field(card, cr, s, 0, "Network name (SSID)", false, x, y, w);
        y += 40.0;
        draw_input_field(card, cr, s, 1, "Passphrase (leave empty if open)", true, x, y, w);
        y += 44.0;
        s->submit_w = 104.0; s->submit_h = 28.0; s->submit_x = x + w - s->submit_w; s->submit_y = y;
        wl_rounded_rect(cr, s->submit_x, s->submit_y, s->submit_w, s->submit_h, t->inner_radius);
        wl_set_color(cr, s->hov_submit ? t->accent : t->surface_hover);
        cairo_fill(cr);
        wl_draw_text(card, cr, "Connect", s->submit_x + s->submit_w * 0.5, s->submit_y + 14.0, 11.5, true,
                     s->hov_submit ? t->accent_fg : t->fg_bright, WL_ALIGN_CENTER);
    } else if (s->prompt == PROMPT_EAP) {
        char pr[128];
        snprintf(pr, sizeof(pr), "Enterprise 802.1X · %s", s->target_ssid);
        wl_draw_text_ellipsis(card, cr, pr, x + 2.0, y + 10.0, w - 4.0, 12.0, true, t->fg_bright);
        y += 26.0;

        /* EAP Method switcher row */
        s->method_y = y;
        wl_rounded_rect(cr, x, y, w, 28.0, t->inner_radius);
        wl_set_color(cr, s->hov_method ? t->surface_hover : t->surface);
        cairo_fill(cr);
        wl_draw_text(card, cr, "Method", x + 10.0, y + 14.0, 11.0, false, t->muted, WL_ALIGN_LEFT);
        wl_draw_text(card, cr, EAP_LABELS[s->eap_method], x + w - 22.0, y + 14.0, 11.5, true, t->fg_bright, WL_ALIGN_RIGHT);
        wl_draw_icon(card, cr, "󰅀", x + w - 10.0, y + 14.0, 11.0, false, t->muted);
        y += 36.0;

        draw_input_field(card, cr, s, 0, "Identity (e.g. user@university.edu)", false, x, y, w);
        y += 40.0;
        draw_input_field(card, cr, s, 1, "Password", true, x, y, w);
        y += 40.0;
        draw_input_field(card, cr, s, 2, "CA cert path (optional, system CAs default)", false, x, y, w);
        y += 44.0;

        s->submit_w = 132.0; s->submit_h = 28.0; s->submit_x = x + w - s->submit_w; s->submit_y = y;
        wl_rounded_rect(cr, s->submit_x, s->submit_y, s->submit_w, s->submit_h, t->inner_radius);
        wl_set_color(cr, s->hov_submit ? t->accent : t->surface_hover);
        cairo_fill(cr);
        wl_draw_text(card, cr, "Save & Connect", s->submit_x + s->submit_w * 0.5, s->submit_y + 14.0, 11.5, true,
                     s->hov_submit ? t->accent_fg : t->fg_bright, WL_ALIGN_CENTER);
    } else {
        if (s->wired_if[0]) {
            double cy = y + 13.0;
            wl_draw_icon(card, cr, "󰈀", x + 13.0, cy, 12.5, false, t->fg_bright);
            wl_draw_text(card, cr, s->wired_if, x + 28.0, cy, 11.5, true, t->fg_bright, WL_ALIGN_LEFT);
            wl_draw_text(card, cr, s->wired_ip, x + w - 8.0, cy, 10.5, false, t->muted, WL_ALIGN_RIGHT);
            y += 30.0;
        }

        if (!s->powered) {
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

                    bool is_eap = (strcmp(n->security, "8021x") == 0);
                    bool show_ip = (n->connected && s->ip[0] && !bssid[0] && !essid[0]);
                    double right_res = show_ip ? 136.0 : (is_eap ? 92.0 : 62.0);
                    wl_draw_text_ellipsis(card, cr, n->ssid, x + 24.0, cy, w - right_res - 24.0, 12.0, n->connected,
                                          (n->connected || hot) ? t->fg_bright : t->fg);

                    if (bssid[0] && strcmp(bssid, n->ssid) == 0) {
                        wl_draw_text(card, cr, blbl, x + w - 10.0, cy, 11.0, false, t->muted, WL_ALIGN_RIGHT);
                    } else if (essid[0] && strcmp(essid, n->ssid) == 0) {
                        wl_draw_text(card, cr, elbl, x + w - 10.0, cy, 10.5, false, t->warn, WL_ALIGN_RIGHT);
                    } else {
                        wl_draw_signal_bars(card, cr, x + w - 26.0, cy, n->bars);
                        if (show_ip) {
                            wl_draw_text(card, cr, s->ip, x + w - 34.0, cy, 10.5, false, t->muted, WL_ALIGN_RIGHT);
                        } else if (is_eap && !n->connected) {
                            wl_draw_text(card, cr, "802.1X", x + w - 34.0, cy, 10.0, false, t->muted, WL_ALIGN_RIGHT);
                        } else if (strcmp(n->security, "open") != 0 && !n->connected) {
                            wl_draw_icon(card, cr, "󰌾", x + w - 37.0, cy, 11.0, false, t->muted);
                        }
                    }
                    y += ROW_H + 2.0;
                }
            }

            if (s->full) {
                /* + Hidden network */
                s->hidden_row_y = y;
                bool hhot = (s->hov_hidden || s->kb_idx == nn);
                wl_draw_row_bg(card, cr, x, y, w, ROW_H, hhot);
                wl_draw_icon(card, cr, "󰐕", x + 13.0, y + ROW_H * 0.5, 12.5, false, hhot ? t->fg_bright : t->muted);
                wl_draw_text(card, cr, "Hidden network", x + 28.0, y + ROW_H * 0.5, 11.5, false,
                             hhot ? t->fg_bright : t->muted, WL_ALIGN_LEFT);
                y += ROW_H + 2.0;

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
                        bool hot = (s->hov_known == i || s->kb_idx == nn + 1 + i);
                        bool is_cur = (s->connected_ssid[0] && strcmp(s->connected_ssid, s->known[i]) == 0);
                        wl_draw_row_bg(card, cr, x, y, w, ROW_H, hot);
                        double cy = y + ROW_H * 0.5;
                        wl_draw_status_dot(card, cr, x + 12.0, cy, is_cur);
                        wl_draw_text_ellipsis(card, cr, s->known[i], x + 24.0, cy, w - 96.0, 12.0, is_cur,
                                              (is_cur || hot) ? t->fg_bright : t->fg);

                        if (s->confirm_forget == i) {
                            double fw = 64.0, fh = 22.0;
                            wl_rounded_rect(cr, x + w - fw - 6.0, cy - fh * 0.5, fw, fh, 5.0);
                            wl_set_color(cr, t->accent);
                            cairo_fill(cr);
                            wl_draw_text(card, cr, "forget?", x + w - fw * 0.5 - 6.0, cy, 10.5, true, t->accent_fg, WL_ALIGN_CENTER);
                        } else if (s->hov_known == i) {
                            wl_draw_icon(card, cr, "󰅖", x + w - 14.0, cy, 13.0, false,
                                         (s->hov_forget == i) ? t->accent : t->muted);
                        }
                        y += ROW_H + 2.0;
                    }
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
    bool ohid = s->hov_hidden, omet = s->hov_method, osub = s->hov_submit;

    s->hov_net = -1; s->hov_known = -1; s->hov_forget = -1;
    s->hov_hidden = false; s->hov_method = false; s->hov_submit = false;
    s->hov_switch = hit(cx, cy, s->sw_x - 3, s->sw_y - 4, 34, 23);
    s->hov_mode   = hit(cx, cy, s->mode_x, s->mode_y, BTN_SZ, BTN_SZ);
    s->hov_scan   = (s->powered && s->prompt == PROMPT_NONE && hit(cx, cy, s->scan_x, s->scan_y, BTN_SZ, BTN_SZ));
    s->hov_eye    = (s->prompt != PROMPT_NONE && hit(cx, cy, s->eye_x, s->eye_y, BTN_SZ, BTN_SZ));

    if (s->prompt != PROMPT_NONE) {
        s->hov_method = (s->prompt == PROMPT_EAP && hit(cx, cy, PAD_X, s->method_y, card->card_w - 2 * PAD_X, 28.0));
        s->hov_submit = hit(cx, cy, s->submit_x, s->submit_y, s->submit_w, s->submit_h);
    } else if (s->powered && cy >= s->body_y && cy <= s->body_y + s->body_h &&
               cx >= PAD_X && cx <= card->card_w - PAD_X) {
        int nn = vis_nets(s);
        for (int i = 0; i < nn; i++) {
            if (cy >= s->net_y[i] && cy <= s->net_y[i] + ROW_H) { s->hov_net = i; break; }
        }
        if (s->full && s->hov_net < 0) {
            if (cy >= s->hidden_row_y && cy <= s->hidden_row_y + ROW_H) s->hov_hidden = true;
            else {
                double fx0 = card->card_w - PAD_X - (s->confirm_forget >= 0 ? 72.0 : 28.0);
                for (int i = 0; i < s->nknown; i++) {
                    if (cy >= s->known_y[i] && cy <= s->known_y[i] + ROW_H) {
                        s->hov_known = i;
                        if (cx >= fx0) s->hov_forget = i;
                        break;
                    }
                }
            }
        }
    }

    if (s->hov_net >= 0 || s->hov_known >= 0 || s->hov_hidden) s->kb_idx = -1;

    if (on != s->hov_net || ok != s->hov_known || of != s->hov_forget || os != s->hov_switch ||
        om != s->hov_mode || osc != s->hov_scan || oe != s->hov_eye ||
        ohid != s->hov_hidden || omet != s->hov_method || osub != s->hov_submit) {
        wl_card_redraw(card);
    }
    return s->hov_net >= 0 || s->hov_known >= 0 || s->hov_hidden || s->hov_switch ||
           s->hov_mode || s->hov_scan || s->hov_eye || s->hov_method || s->hov_submit;
}

static void open_prompt(WlCard *card, WifiState *s, PromptKind pk, const char *ssid) {
    s->prompt = pk;
    s->show_pass = false;
    s->field_focus = 0;
    for (int i = 0; i < 3; i++) { explicit_bzero(s->fbuf[i], sizeof(s->fbuf[i])); s->flen[i] = 0; }
    snprintf(s->target_ssid, sizeof(s->target_ssid), "%s", ssid ? ssid : "");
    s->scroll_y = 0.0;
    sync_size(card, s);
}

static void submit_prompt(WlCard *card, WifiState *s) {
    if (s->prompt == PROMPT_PSK) {
        if (s->flen[0] == 0) return;
        char ssid[96], pass[192];
        snprintf(ssid, sizeof(ssid), "%s", s->target_ssid);
        snprintf(pass, sizeof(pass), "%s", s->fbuf[0]);
        open_prompt(card, s, PROMPT_NONE, NULL);
        start_wifi_task(card, s, ssid, pass, NULL, NULL, 0, 0, false, "connecting…");
        explicit_bzero(pass, sizeof(pass));
    } else if (s->prompt == PROMPT_HIDDEN) {
        if (s->flen[0] == 0) return;
        char ssid[96], pass[192];
        snprintf(ssid, sizeof(ssid), "%.95s", s->fbuf[0]);
        snprintf(pass, sizeof(pass), "%.191s", s->fbuf[1]);
        open_prompt(card, s, PROMPT_NONE, NULL);
        start_wifi_task(card, s, ssid, pass, NULL, NULL, 0, 3, false, "connecting…");
        explicit_bzero(pass, sizeof(pass));
    } else if (s->prompt == PROMPT_EAP) {
        if (s->flen[0] == 0 || s->flen[1] == 0) return;
        char ssid[96], ident[192], pass[192], ca[192];
        snprintf(ssid, sizeof(ssid), "%s", s->target_ssid);
        snprintf(ident, sizeof(ident), "%.191s", s->fbuf[0]);
        snprintf(pass, sizeof(pass), "%.191s", s->fbuf[1]);
        snprintf(ca, sizeof(ca), "%.191s", s->fbuf[2]);
        int em = s->eap_method;
        open_prompt(card, s, PROMPT_NONE, NULL);
        start_wifi_task(card, s, ssid, pass, ident, ca, em, 4, false, "provisioning…");
        explicit_bzero(pass, sizeof(pass));
    }
}

static void toggle_full(WlCard *card, WifiState *s) {
    s->full = !s->full;
    s->scroll_y = 0.0;
    s->kb_idx = -1;
    s->confirm_forget = -1;
    if (s->full && s->powered) { trigger_scan(s); card->tick_ms = 1800; }
    wifi_refresh(s);
    sync_size(card, s);
}

static void activate_net(WlCard *card, WifiState *s, int idx) {
    if (idx < 0 || idx >= vis_nets(s)) return;
    WifiNet *n = &s->nets[idx];

    /* If known PSK auth just failed, forget stale password and prompt cleanly */
    bool retry_stale = false;
    pthread_mutex_lock(&s->mu);
    if (s->err_retry_psk && strcmp(s->err_ssid, n->ssid) == 0) {
        retry_stale = true;
        s->err_ssid[0] = '\0'; s->err_retry_psk = false;
    }
    pthread_mutex_unlock(&s->mu);
    if (retry_stale) {
        char *fg[] = { "iwctl", "known-networks", n->ssid, "forget", NULL };
        run_wait(fg);
        open_prompt(card, s, PROMPT_PSK, n->ssid);
        return;
    }

    if (n->connected) {
        start_wifi_task(card, s, n->ssid, NULL, NULL, NULL, 0, 1, false, "disconnecting…");
    } else if (n->known || strcmp(n->security, "open") == 0) {
        start_wifi_task(card, s, n->ssid, NULL, NULL, NULL, 0, 0,
                        n->known && strcmp(n->security, "psk") == 0, "connecting…");
    } else if (strcmp(n->security, "8021x") == 0) {
        open_prompt(card, s, PROMPT_EAP, n->ssid);
    } else {
        open_prompt(card, s, PROMPT_PSK, n->ssid);
    }
}

static void cb_click(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    WifiState *s = (WifiState *)ud;
    if (btn != BTN_LEFT) return;

    if (s->hov_switch) {
        open_prompt(card, s, PROMPT_NONE, NULL);
        wifi_set_powered(s, !s->powered);
        wifi_refresh(s);
        if (s->full && s->powered) { trigger_scan(s); card->tick_ms = 1800; }
        sync_size(card, s);
        return;
    }
    if (s->hov_mode) { open_prompt(card, s, PROMPT_NONE, NULL); toggle_full(card, s); return; }

    if (s->prompt != PROMPT_NONE) {
        if (s->hov_eye) { s->show_pass = !s->show_pass; wl_card_redraw(card); return; }
        if (s->hov_method) { s->eap_method = (s->eap_method + 1) % 3; wl_card_redraw(card); return; }
        if (s->hov_submit) { submit_prompt(card, s); return; }
        int nf = (s->prompt == PROMPT_EAP) ? 3 : (s->prompt == PROMPT_HIDDEN ? 2 : 1);
        for (int i = 0; i < nf; i++) {
            if (cx >= PAD_X && cx <= card->card_w - PAD_X && cy >= s->field_y[i] && cy <= s->field_y[i] + 32.0) {
                s->field_focus = i;
                wl_card_redraw(card);
                return;
            }
        }
        return;
    }

    if (s->hov_scan) { trigger_scan(s); card->tick_ms = 1500; wl_card_redraw(card); return; }
    if (s->hov_hidden) { open_prompt(card, s, PROMPT_HIDDEN, ""); return; }
    if (s->hov_net >= 0) { s->confirm_forget = -1; activate_net(card, s, s->hov_net); return; }

    if (s->full && s->hov_forget >= 0 && s->hov_forget < s->nknown) {
        if (s->confirm_forget == s->hov_forget) {
            int idx = s->hov_forget;
            s->confirm_forget = -1;
            start_wifi_task(card, s, s->known[idx], NULL, NULL, NULL, 0, 2, false, "forgetting…");
        } else {
            s->confirm_forget = s->hov_forget;
            wl_card_redraw(card);
        }
        return;
    }
    s->confirm_forget = -1;
    if (s->full && s->hov_known >= 0 && s->hov_known < s->nknown) {
        start_wifi_task(card, s, s->known[s->hov_known], NULL, NULL, NULL, 0, 0, true, "connecting…");
    }
}

static void cb_scroll(WlCard *card, double cx, double cy, double dy, void *ud) {
    (void)cx; (void)cy;
    WifiState *s = (WifiState *)ud;
    if (s->max_scroll <= 0.5) return;
    s->scroll_y = fmax(0.0, fmin(s->max_scroll, s->scroll_y + dy * 2.5));
    wl_card_redraw(card);
}

static void paste_into_field(WifiState *s, int f) {
    FILE *fp = popen("wl-paste -n 2>/dev/null", "r");
    if (!fp) return;
    char tmp[192];
    size_t n = fread(tmp, 1, sizeof(tmp) - 1, fp);
    pclose(fp);
    for (size_t i = 0; i < n && s->flen[f] + 1 < sizeof(s->fbuf[f]); i++) {
        if (tmp[i] == '\r' || tmp[i] == '\n') break;
        s->fbuf[f][s->flen[f]++] = tmp[i];
    }
    s->fbuf[f][s->flen[f]] = '\0';
}

static void cb_key(WlCard *card, xkb_keysym_t sym, const char *utf8, bool ctrl, bool shift, void *ud) {
    WifiState *s = (WifiState *)ud;
    if (s->prompt != PROMPT_NONE) {
        int nf = (s->prompt == PROMPT_EAP) ? 3 : (s->prompt == PROMPT_HIDDEN ? 2 : 1);
        int f = s->field_focus;
        if (sym == XKB_KEY_Escape) {
            open_prompt(card, s, PROMPT_NONE, NULL);
        } else if (sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab) {
            s->field_focus = shift ? ((f + nf - 1) % nf) : ((f + 1) % nf);
            wl_card_redraw(card);
        } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            if (f + 1 < nf && s->prompt != PROMPT_EAP && s->flen[f + 1] == 0 && s->prompt == PROMPT_HIDDEN && f == 0) {
                s->field_focus = 1; wl_card_redraw(card);
            } else if (s->prompt == PROMPT_EAP && f == 0 && s->flen[1] == 0) {
                s->field_focus = 1; wl_card_redraw(card);
            } else {
                submit_prompt(card, s);
            }
        } else if (ctrl && (sym == XKB_KEY_v || sym == XKB_KEY_V)) {
            paste_into_field(s, f);
            wl_card_redraw(card);
        } else if (sym == XKB_KEY_BackSpace) {
            if (s->flen[f] > 0) {
                s->flen[f]--;
                while (s->flen[f] > 0 && (((unsigned char)s->fbuf[f][s->flen[f]] & 0xc0) == 0x80)) s->flen[f]--;
                s->fbuf[f][s->flen[f]] = '\0';
                wl_card_redraw(card);
            }
        } else if (!ctrl && utf8[0] && (unsigned char)utf8[0] >= 0x20) {
            size_t ulen = strlen(utf8);
            if (s->flen[f] + ulen < sizeof(s->fbuf[f])) {
                memcpy(s->fbuf[f] + s->flen[f], utf8, ulen);
                s->flen[f] += ulen;
                s->fbuf[f][s->flen[f]] = '\0';
                wl_card_redraw(card);
            }
        }
        return;
    }

    int tot = total_kb_rows(s), nn = vis_nets(s);
    switch (sym) {
        case XKB_KEY_Escape: case XKB_KEY_q: wl_card_quit(card); return;
        case XKB_KEY_Tab: toggle_full(card, s); return;
        case XKB_KEY_r: if (s->powered) { trigger_scan(s); card->tick_ms = 1500; wl_card_redraw(card); } return;
        case XKB_KEY_Down: case XKB_KEY_j:
            if (tot > 0) { s->kb_idx = (s->kb_idx + 1) % tot; s->hov_net = -1; s->hov_known = -1; s->confirm_forget = -1; wl_card_redraw(card); }
            return;
        case XKB_KEY_Up: case XKB_KEY_k:
            if (tot > 0) { s->kb_idx = (s->kb_idx <= 0) ? (tot - 1) : (s->kb_idx - 1); s->hov_net = -1; s->hov_known = -1; s->confirm_forget = -1; wl_card_redraw(card); }
            return;
        case XKB_KEY_Return: case XKB_KEY_KP_Enter: case XKB_KEY_space:
            if (s->kb_idx >= 0 && s->kb_idx < nn) activate_net(card, s, s->kb_idx);
            else if (s->full && s->kb_idx == nn) open_prompt(card, s, PROMPT_HIDDEN, "");
            else if (s->full && s->kb_idx > nn && s->kb_idx < tot) {
                start_wifi_task(card, s, s->known[s->kb_idx - nn - 1], NULL, NULL, NULL, 0, 0, true, "connecting…");
            }
            return;
        default: break;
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
    s.hov_net = -1; s.hov_known = -1; s.hov_forget = -1; s.confirm_forget = -1;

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
