/*
 * audiopick — Pure-Wayland PipeWire audio popover & segmented mixer built on wl_card.h
 *
 * Unified v4 Grammar (shared 1:1 with wllink Android Media tab):
 *   - Invariant 2-row NowPlaying atom across Compact Popover & Full Apps:
 *       Row A: [•] Title — Artist  ···  ⏮  ⏯  ⏭  (honest skip/0:00, dimmed when unavailable)
 *       Row B: mm:ss ━━━━━──── mm:ss  (2px monochrome hairline, 3px + scrub dot on hover/drag)
 *   - Compact mode (left-click, 356px): master volume, dot-led output rows, invariant NowPlaying.
 *   - Full mode (--full, 484px): centered OS-native modal with flat Devices | Apps tabs,
 *       Design 1 Quiet Sandwich app rows (App · 󰕾 slider · Route ⌄; live % on hover/drag)
 *       above the invariant NowPlaying atom.
 *   - Native zero-fork sd-bus MPRIS discovery & control (no playerctl/busctl subshells).
 */

#include "wl_card.h"
#include <systemd/sd-bus.h>
#include <sys/wait.h>

#define COMPACT_W      356.0
#define FULL_W         484.0
#define PAD_X_COMPACT  18.0
#define PAD_X_FULL     20.0
#define PAD_TOP        14.0
#define PAD_BOT        16.0
#define HDR_H          28.0
#define ROW_H          30.0
#define APP_PLAIN_H    48.0
#define APP_MP_LIVE_H  79.0
#define APP_MP_SEEK_H  103.0
#define REC_H          28.0
#define PROF_H         30.0
#define BTN_SZ         24.0
#define MEDIA_BTN_STEP 30.0
#define DD_ROW_H       28.0
#define MAX_CARD_H     640.0
#define MAX_NODES       16
#define MAX_APPS        20
#define MAX_APP_STREAMS 8
#define MAX_CARDS       8
#define MAX_PROFS   16
#define MAX_PLAYERS 8

typedef struct {
    int idx;
    char pw_name[128];
    char name[96];
    double vol;
    bool muted;
    bool is_default;     /* Current active default.audio.{sink,source} */
    bool is_cfg_default; /* Saved persistent default.configured.audio.{sink,source} */
    bool is_bt;
} AudioNode;

typedef struct {
    int virtual_sink_idx;
    char slug[96];
    int hw_sink_idx;
} FilterMap;

typedef struct {
    char bus_name[128];
    char track_id[192];
    char app[48];
    char app_key[48];
    char status[20];
    char title[128];
    char artist[96];
    bool can_prev;
    bool can_next;
    bool can_seek;
    int64_t pos_ms;
    int64_t dur_ms;
    double pos_ref_ms;
    double row_y;
    double prev_x, play_x, next_x;
    double seek_x, seek_y, seek_w, seek_h;
} MediaPlayer;

typedef struct {
    int ids[MAX_APP_STREAMS];       /* PipeWire sink-input object.serial(s) */
    int node_ids[MAX_APP_STREAMS];  /* PipeWire node bound-id(s) for pw-metadata */
    int raw_sinks[MAX_APP_STREAMS];
    int nstreams;                   /* 0 if paused MPRIS-only */
    int sink_idx;                   /* resolved hardware sink idx */
    bool pinned;                    /* true when explicit app.route.<key> rule is set */
    char name[96];
    char app_key[48];
    double vol;
    bool muted;
    int mp_idx;                     /* linked MediaPlayer index, or -1 */
    double block_y;
    double sl_x, sl_y, sl_w, sl_h;
    double mu_x, mu_y, mu_w, mu_h;
    double rt_x, rt_y, rt_w, rt_h;
} AppStream;

typedef struct {
    int id;
    char name[96];
    bool muted;
    double mu_x, mu_y, mu_w, mu_h;
} RecStream;

typedef struct {
    char name[128];
    char desc[96];
    char active_prof[96];
    char prof_names[MAX_PROFS][96];
    char prof_descs[MAX_PROFS][96];
    int nprofs;
    double row_y;
    double chip_x, chip_y, chip_w, chip_h;
} AudioCard;

typedef struct {
    char app_key[48];
    char route_pw[128];
    bool has_vol;
    double vol;
    bool has_mute;
    bool muted;
} SavedRule;

typedef enum {
    DD_NONE = 0,
    DD_APP_SINK,
    DD_CARD_PROF,
} DropdownKind;

typedef struct {
    bool full;
    int tab; /* 0 = Devices, 1 = Apps (used in full mode) */
    sd_bus *bus;
    double sink_vol;
    bool sink_muted;
    double src_vol;
    bool src_muted;

    char meta_cur_sink[128];
    char meta_cfg_sink[128];
    char meta_cur_src[128];
    char meta_cfg_src[128];

    AudioNode sinks[MAX_NODES];
    int nsinks;
    AudioNode sources[MAX_NODES];
    int nsources;
    FilterMap fmaps[MAX_NODES];
    int nfmaps;
    AppStream apps[MAX_APPS];
    int napps;
    RecStream recs[MAX_APPS];
    int nrecs;
    AudioCard cards[MAX_CARDS];
    int ncards;
    MediaPlayer players[MAX_PLAYERS];
    int nplayers;
    SavedRule rules[MAX_APPS];
    int nrules;

    /* Floating dropdown menu overlay state (zero layout shift) */
    DropdownKind dd_kind;
    int dd_target;
    double dd_x, dd_y, dd_w, dd_h;
    int dd_nitems;
    int dd_hov;

    /* Layout & scrolling */
    double content_h, body_y, body_h, scroll_y, max_scroll;
    double tab_dev_x, tab_dev_y, tab_dev_w, tab_dev_h;
    double tab_app_x, tab_app_y, tab_app_w, tab_app_h;
    double sink_sl_x, sink_sl_y, sink_sl_w, sink_sl_h;
    double sink_mu_x, sink_mu_y, sink_mu_w, sink_mu_h;
    double src_sl_x, src_sl_y, src_sl_w, src_sl_h;
    double src_mu_x, src_mu_y, src_mu_w, src_mu_h;
    double sink_row_y[MAX_NODES];
    double src_row_y[MAX_NODES];
    double eq_x, eq_y, mode_x, mode_y;
    double media_refresh_at_ms;
    int tick_count;

    /* Interaction */
    int kb_idx;
    int hov_tab; /* -1 = none, 0 = Devices, 1 = Apps */
    int hov_sink, hov_sink_mu_i;
    int hov_src, hov_src_mu_i;
    int hov_app_sl, hov_app_mu, hov_app_rt;
    int hov_rec_mu;
    int hov_card;
    bool hov_sink_sl, hov_sink_mu, hov_src_sl, hov_src_mu;
    bool hov_eq, hov_mode;
    int hov_media_idx;
    int hov_media_btn; /* 0=none, 1=prev/0:00, 2=play, 3=next */
    int hov_seek_idx;  /* -1=none, else MediaPlayer index */

    int drag_target; /* 0=none, 1=sink, 2=src, 100+i=app i vol, 200+m=player m seek */
    double last_cmd_ms;
    double last_user_vol_ms;
    bool sink_vol_dirty;
    bool src_vol_dirty;
    int app_vol_dirty; /* -1 = none */
} AudioState;

static inline double card_pad_x(const AudioState *s) {
    return s->full ? PAD_X_FULL : PAD_X_COMPACT;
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

/* Synchronous short helper (~3ms) to eliminate pw-metadata race conditions */
static void run_wait(char *const argv[]) {
    pid_t p = fork();
    if (p == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        execvp(argv[0], argv);
        _exit(127);
    } else if (p > 0) {
        waitpid(p, NULL, 0);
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

static void norm_app_key(const char *src, char *out, size_t sz) {
    size_t k = 0;
    for (const char *p = src; *p && k + 1 < sz; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '-' || c == '_') out[k++] = (char)tolower(c);
        else out[k++] = '_';
    }
    out[k] = '\0';
}

static void resolve_mpris_app_name(const char *bus_name, const char *identity, char *out, size_t sz) {
    const char *inst = strstr(bus_name, ".instance");
    if (inst && isdigit((unsigned char)inst[9])) {
        long pid = atol(inst + 9);
        if (pid > 1) {
            char p[64], comm[48] = {0};
            snprintf(p, sizeof(p), "/proc/%ld/comm", pid);
            FILE *f = fopen(p, "r");
            if (f) {
                if (fgets(comm, sizeof(comm), f)) {
                    comm[strcspn(comm, "\r\n")] = '\0';
                    if (comm[0]) {
                        if (strcmp(comm, "helium") == 0) snprintf(out, sz, "Helium");
                        else if (strcmp(comm, "firefox") == 0) snprintf(out, sz, "Firefox");
                        else if (strcmp(comm, "zen-bin") == 0) snprintf(out, sz, "Zen");
                        else snprintf(out, sz, "%.*s", (int)(sz - 1), comm);
                        fclose(f);
                        return;
                    }
                }
                fclose(f);
            }
        }
    }
    if (identity && identity[0]) {
        snprintf(out, sz, "%.*s", (int)(sz - 1), identity);
        return;
    }
    const char *short_n = bus_name;
    if (strncmp(bus_name, "org.mpris.MediaPlayer2.", 23) == 0) short_n = bus_name + 23;
    snprintf(out, sz, "%.*s", (int)(sz - 1), short_n);
    char *dot = strchr(out, '.');
    if (dot) *dot = '\0';
}

static void clean_device_name(char *s) {
    char *p = s;
    while (*p == ' ') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    const char *trim[] = {
        " Analog Stereo", " Digital Stereo (HDMI)", " Digital Stereo",
        " Pro Audio", " Controller", " Family 17h/19h/1ah", " Family 17h/19h",
        " Renoir/Cezanne", "Renoir/Cezanne ", " Renoir Radeon High Definition Audio",
        " ACP/ACP3X/ACP6x", NULL
    };
    for (int i = 0; trim[i]; i++) {
        char *hit = strstr(s, trim[i]);
        if (hit) memmove(hit, hit + strlen(trim[i]), strlen(hit + strlen(trim[i])) + 1);
    }
    size_t l = strlen(s);
    while (l > 0 && isspace((unsigned char)s[l - 1])) s[--l] = '\0';
}

static void shorten_profile_desc(const char *raw, char *out, size_t sz) {
    if (strcmp(raw, "Off") == 0) { snprintf(out, sz, "Off"); return; }
    if (strstr(raw, "A2DP Sink")) {
        const char *c = strstr(raw, "codec ");
        if (c) {
            c += 6;
            const char *e = strchr(c, ')');
            int len = e ? (int)(e - c) : (int)strlen(c);
            if (len > 0 && len < 40) {
                snprintf(out, sz, "A2DP · %.*s", len, c);
                return;
            }
        }
        snprintf(out, sz, "A2DP Stereo");
        return;
    }
    if (strstr(raw, "Headset Head Unit")) {
        const char *c = strstr(raw, "codec ");
        if (c) {
            c += 6;
            const char *e = strchr(c, ')');
            int len = e ? (int)(e - c) : (int)strlen(c);
            if (len > 0 && len < 40) {
                snprintf(out, sz, "Handsfree · %.*s", len, c);
                return;
            }
        }
        snprintf(out, sz, "Handsfree Mic");
        return;
    }
    if (strstr(raw, "Analog Stereo Duplex")) { snprintf(out, sz, "Analog Duplex"); return; }
    if (strstr(raw, "Analog Stereo Output")) { snprintf(out, sz, "Analog Out"); return; }
    if (strstr(raw, "Analog Stereo Input"))  { snprintf(out, sz, "Analog In"); return; }
    if (strstr(raw, "HDMI") || strstr(raw, "DisplayPort")) { snprintf(out, sz, "HDMI / DP"); return; }
    if (strstr(raw, "Pro Audio")) { snprintf(out, sz, "Pro Audio"); return; }
    snprintf(out, sz, "%.*s", (int)(sz - 1), raw);
    char *par = strchr(out, '(');
    if (par && par > out + 3) { *par = '\0'; size_t l = strlen(out); while (l > 0 && out[l - 1] == ' ') out[--l] = '\0'; }
}

static double parse_vol_pct(const char *line) {
    const char *pct = strchr(line, '%');
    if (!pct) return 1.0;
    const char *q = pct - 1;
    while (q > line && isdigit((unsigned char)*q)) q--;
    return atoi(q + 1) / 100.0;
}

static void parse_json_name_val(const char *val, char *out, size_t sz) {
    out[0] = '\0';
    const char *p = strstr(val, "\"name\"");
    if (!p) return;
    p = strchr(p + 6, ':');
    if (!p) return;
    p = strchr(p + 1, '"');
    if (!p) return;
    p++;
    const char *e = strchr(p, '"');
    if (!e || e <= p) return;
    size_t len = (size_t)(e - p);
    if (len >= sz) len = sz - 1;
    memcpy(out, p, len);
    out[len] = '\0';
}

static SavedRule *find_or_add_rule(AudioState *s, const char *app_key) {
    for (int i = 0; i < s->nrules; i++) {
        if (strcmp(s->rules[i].app_key, app_key) == 0) return &s->rules[i];
    }
    if (s->nrules >= MAX_APPS) return NULL;
    SavedRule *r = &s->rules[s->nrules++];
    memset(r, 0, sizeof(*r));
    snprintf(r->app_key, sizeof(r->app_key), "%.47s", app_key);
    return r;
}

/* Single pw-metadata query loads current/configured defaults AND per-app routing/vol rules */
static void refresh_pw_metadata(AudioState *s) {
    s->nrules = 0;
    s->meta_cur_sink[0] = '\0';
    s->meta_cfg_sink[0] = '\0';
    s->meta_cur_src[0]  = '\0';
    s->meta_cfg_src[0]  = '\0';

    FILE *fp = popen("pw-metadata -n default 2>/dev/null", "r");
    if (!fp) return;
    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        char *kp = strstr(line, "key:'");
        if (!kp) continue;
        kp += 5;
        char *ke = strchr(kp, '\'');
        if (!ke) continue;
        *ke = '\0';
        char *vp = strstr(ke + 1, "value:'");
        if (!vp) continue;
        vp += 7;
        char *ve = strchr(vp, '\'');
        if (!ve) continue;
        *ve = '\0';

        if (strcmp(kp, "default.audio.sink") == 0) {
            parse_json_name_val(vp, s->meta_cur_sink, sizeof(s->meta_cur_sink));
        } else if (strcmp(kp, "default.configured.audio.sink") == 0) {
            parse_json_name_val(vp, s->meta_cfg_sink, sizeof(s->meta_cfg_sink));
        } else if (strcmp(kp, "default.audio.source") == 0) {
            parse_json_name_val(vp, s->meta_cur_src, sizeof(s->meta_cur_src));
        } else if (strcmp(kp, "default.configured.audio.source") == 0) {
            parse_json_name_val(vp, s->meta_cfg_src, sizeof(s->meta_cfg_src));
        } else if (strncmp(kp, "app.route.", 10) == 0 && kp[10]) {
            SavedRule *r = find_or_add_rule(s, kp + 10);
            if (r) snprintf(r->route_pw, sizeof(r->route_pw), "%.127s", vp);
        } else if (strncmp(kp, "app.vol.", 8) == 0 && kp[8]) {
            SavedRule *r = find_or_add_rule(s, kp + 8);
            if (r) { r->has_vol = true; r->vol = fmax(0.0, fmin(1.5, atof(vp))); }
        } else if (strncmp(kp, "app.mute.", 9) == 0 && kp[9]) {
            SavedRule *r = find_or_add_rule(s, kp + 9);
            if (r) { r->has_mute = true; r->muted = (strcmp(vp, "true") == 0); }
        }
    }
    pclose(fp);
}

static void save_app_meta(const char *kind, const char *app_key, const char *val) {
    if (!app_key || !app_key[0]) return;
    char key[96];
    snprintf(key, sizeof(key), "app.%s.%s", kind, app_key);
    char *av[] = { "pw-metadata", "-n", "default", "0", key, (char *)val, "Spa:String", NULL };
    run_bg(av);
}

static int default_sink_idx(const AudioState *s) {
    for (int i = 0; i < s->nsinks; i++) if (s->sinks[i].is_default) return s->sinks[i].idx;
    return s->nsinks > 0 ? s->sinks[0].idx : -1;
}

static int sink_idx_by_pw_name(const AudioState *s, const char *pw_name) {
    for (int i = 0; i < s->nsinks; i++) {
        if (strcmp(s->sinks[i].pw_name, pw_name) == 0) return s->sinks[i].idx;
    }
    return -1;
}

static int resolve_hw_sink_idx(const AudioState *s, int raw_sink_idx) {
    for (int i = 0; i < s->nsinks; i++) {
        if (s->sinks[i].idx == raw_sink_idx) return raw_sink_idx;
    }
    for (int i = 0; i < s->nfmaps; i++) {
        if (s->fmaps[i].virtual_sink_idx == raw_sink_idx && s->fmaps[i].hw_sink_idx >= 0) {
            return s->fmaps[i].hw_sink_idx;
        }
    }
    return default_sink_idx(s);
}

static void parse_pactl_nodes(AudioState *s, const char *kind, const char *cur_name, const char *cfg_name,
                              AudioNode *arr, int *count, double *def_vol, bool *def_mut) {
    *count = 0;
    bool is_src = (strcmp(kind, "sources") == 0);
    if (!is_src) s->nfmaps = 0;

    char cmd[96];
    snprintf(cmd, sizeof(cmd), "LC_ALL=C pactl list %s 2>/dev/null", kind);
    FILE *fp = popen(cmd, "r");
    if (!fp) return;

    const char *hdr = is_src ? "Source #" : "Sink #";
    size_t hdr_l = strlen(hdr);

    int cur_idx = -1;
    char pw_name[128] = {0}, desc[128] = {0};
    double vol = 1.0;
    bool muted = false, is_virtual = false;

    char line[512];
    while (1) {
        bool eof = (fgets(line, sizeof(line), fp) == NULL);
        bool nb = (!eof && strncmp(line, hdr, hdr_l) == 0);
        if ((eof || nb) && cur_idx >= 0) {
            if (!is_src && strncmp(pw_name, "effect_input.pweq.", 18) == 0 && s->nfmaps < MAX_NODES) {
                FilterMap *fm = &s->fmaps[s->nfmaps++];
                fm->virtual_sink_idx = cur_idx;
                snprintf(fm->slug, sizeof(fm->slug), "%.95s", pw_name + 18);
                fm->hw_sink_idx = -1;
            }
            bool skip = is_virtual ||
                        strstr(pw_name, "effect_input.pweq") != NULL ||
                        strstr(pw_name, "effect_output.pweq") != NULL ||
                        (is_src && strstr(pw_name, ".monitor") != NULL);
            if (!skip && *count < MAX_NODES) {
                AudioNode *n = &arr[(*count)++];
                n->idx = cur_idx;
                snprintf(n->pw_name, sizeof(n->pw_name), "%s", pw_name);
                snprintf(n->name, sizeof(n->name), "%.95s", desc[0] ? desc : pw_name);
                clean_device_name(n->name);
                n->vol = vol;
                n->muted = muted;
                n->is_bt = (strncmp(pw_name, "bluez_", 6) == 0);
                n->is_default = (cur_name[0] && strcmp(cur_name, pw_name) == 0);
                n->is_cfg_default = (cfg_name[0] && strcmp(cfg_name, pw_name) == 0);
                if (n->is_default) { *def_vol = vol; *def_mut = muted; }
            }
            cur_idx = -1; pw_name[0] = '\0'; desc[0] = '\0'; vol = 1.0; muted = false; is_virtual = false;
        }
        if (eof) break;

        if (nb) {
            cur_idx = atoi(line + hdr_l);
        } else if (cur_idx >= 0) {
            char *p = line;
            while (*p == '\t' || *p == ' ') p++;
            if (strncmp(p, "Name: ", 6) == 0) {
                p += 6; p[strcspn(p, "\r\n")] = '\0';
                snprintf(pw_name, sizeof(pw_name), "%.127s", p);
            } else if (strncmp(p, "Description: ", 13) == 0) {
                p += 13; p[strcspn(p, "\r\n")] = '\0';
                snprintf(desc, sizeof(desc), "%.127s", p);
            } else if (strncmp(p, "Mute: yes", 9) == 0) {
                muted = true;
            } else if (strncmp(p, "Volume: ", 8) == 0) {
                vol = parse_vol_pct(p);
            } else if (strstr(p, "node.virtual = \"true\"") &&
                       strncmp(pw_name, "bluez_", 6) != 0 &&
                       strncmp(pw_name, "wllink_", 7) != 0) {
                is_virtual = true;
            }
        }
    }
    pclose(fp);
}

static void refresh_audio_nodes(AudioState *s) {
    refresh_pw_metadata(s);

    char def_sink[128] = {0}, def_src[128] = {0};
    snprintf(def_sink, sizeof(def_sink), "%.127s", s->meta_cur_sink);
    snprintf(def_src, sizeof(def_src), "%.127s", s->meta_cur_src);

    if (!def_sink[0] || (s->full && !def_src[0])) {
        FILE *fp = popen("pactl get-default-sink 2>/dev/null; echo ---; pactl get-default-source 2>/dev/null", "r");
        if (fp) {
            char line[160];
            bool second = false;
            while (fgets(line, sizeof(line), fp)) {
                line[strcspn(line, "\r\n")] = '\0';
                if (strcmp(line, "---") == 0) { second = true; continue; }
                if (!second && !def_sink[0]) snprintf(def_sink, sizeof(def_sink), "%.127s", line);
                else if (second && !def_src[0]) snprintf(def_src, sizeof(def_src), "%.127s", line);
            }
            pclose(fp);
        }
    }

    s->sink_vol = 0.5; s->sink_muted = false;
    s->src_vol = 1.0;  s->src_muted = false;
    parse_pactl_nodes(s, "sinks", def_sink, s->meta_cfg_sink, s->sinks, &s->nsinks, &s->sink_vol, &s->sink_muted);
    if (s->full) {
        parse_pactl_nodes(s, "sources", def_src, s->meta_cfg_src, s->sources, &s->nsources, &s->src_vol, &s->src_muted);
    }
}

static bool query_mpris_player(sd_bus *bus, const char *bus_name, MediaPlayer *mp) {
    memset(mp, 0, sizeof(*mp));
    snprintf(mp->bus_name, sizeof(mp->bus_name), "%.127s", bus_name);

    char *identity = NULL;
    (void)sd_bus_get_property_string(bus, bus_name, "/org/mpris/MediaPlayer2",
                                     "org.mpris.MediaPlayer2", "Identity", NULL, &identity);

    char *status = NULL;
    int r = sd_bus_get_property_string(bus, bus_name, "/org/mpris/MediaPlayer2",
                                       "org.mpris.MediaPlayer2.Player", "PlaybackStatus",
                                       NULL, &status);
    if (r < 0) {
        free(identity);
        return false;
    }
    snprintf(mp->status, sizeof(mp->status), "%.19s", status ? status : "Stopped");
    free(status);

    int can_p = 0, can_n = 0, can_s = 0;
    (void)sd_bus_get_property_trivial(bus, bus_name, "/org/mpris/MediaPlayer2",
                                      "org.mpris.MediaPlayer2.Player", "CanGoPrevious",
                                      NULL, 'b', &can_p);
    (void)sd_bus_get_property_trivial(bus, bus_name, "/org/mpris/MediaPlayer2",
                                      "org.mpris.MediaPlayer2.Player", "CanGoNext",
                                      NULL, 'b', &can_n);
    (void)sd_bus_get_property_trivial(bus, bus_name, "/org/mpris/MediaPlayer2",
                                      "org.mpris.MediaPlayer2.Player", "CanSeek",
                                      NULL, 'b', &can_s);
    mp->can_prev = (can_p != 0);
    mp->can_next = (can_n != 0);
    mp->can_seek = (can_s != 0);

    int64_t pos_us = 0;
    if (sd_bus_get_property_trivial(bus, bus_name, "/org/mpris/MediaPlayer2",
                                    "org.mpris.MediaPlayer2.Player", "Position",
                                    NULL, 'x', &pos_us) >= 0 && pos_us > 0) {
        mp->pos_ms = pos_us / 1000LL;
    }
    mp->pos_ref_ms = wl_now_ms();

    sd_bus_message *reply = NULL;
    r = sd_bus_get_property(bus, bus_name, "/org/mpris/MediaPlayer2",
                            "org.mpris.MediaPlayer2.Player", "Metadata",
                            NULL, &reply, "a{sv}");
    if (r >= 0 && reply) {
        if (sd_bus_message_enter_container(reply, 'a', "{sv}") > 0) {
            while (sd_bus_message_enter_container(reply, 'e', "sv") > 0) {
                const char *key = NULL;
                if (sd_bus_message_read_basic(reply, 's', &key) > 0 && key) {
                    if (strcmp(key, "xesam:title") == 0) {
                        if (sd_bus_message_enter_container(reply, 'v', "s") > 0) {
                            const char *t = NULL;
                            if (sd_bus_message_read_basic(reply, 's', &t) > 0 && t) {
                                snprintf(mp->title, sizeof(mp->title), "%.127s", t);
                            }
                            sd_bus_message_exit_container(reply);
                        } else {
                            sd_bus_message_skip(reply, "v");
                        }
                    } else if (strcmp(key, "xesam:artist") == 0) {
                        const char *contents = NULL;
                        char type = 0;
                        if (sd_bus_message_peek_type(reply, &type, &contents) > 0 &&
                            type == 'v' && contents && strcmp(contents, "as") == 0) {
                            if (sd_bus_message_enter_container(reply, 'v', "as") > 0) {
                                if (sd_bus_message_enter_container(reply, 'a', "s") > 0) {
                                    const char *a = NULL;
                                    size_t pos = 0;
                                    while (sd_bus_message_read_basic(reply, 's', &a) > 0 && a && a[0]) {
                                        if (pos > 0 && pos + 2 < sizeof(mp->artist)) {
                                            mp->artist[pos++] = ',';
                                            mp->artist[pos++] = ' ';
                                        }
                                        size_t al = strlen(a);
                                        if (pos + al >= sizeof(mp->artist)) al = sizeof(mp->artist) - 1 - pos;
                                        memcpy(mp->artist + pos, a, al);
                                        pos += al;
                                        mp->artist[pos] = '\0';
                                    }
                                    sd_bus_message_exit_container(reply);
                                }
                                sd_bus_message_exit_container(reply);
                            }
                        } else if (type == 'v' && contents && strcmp(contents, "s") == 0) {
                            if (sd_bus_message_enter_container(reply, 'v', "s") > 0) {
                                const char *a = NULL;
                                if (sd_bus_message_read_basic(reply, 's', &a) > 0 && a) {
                                    snprintf(mp->artist, sizeof(mp->artist), "%.95s", a);
                                }
                                sd_bus_message_exit_container(reply);
                            }
                        } else {
                            sd_bus_message_skip(reply, "v");
                        }
                    } else if (strcmp(key, "mpris:length") == 0) {
                        const char *contents = NULL;
                        char type = 0;
                        if (sd_bus_message_peek_type(reply, &type, &contents) > 0 &&
                            type == 'v' && contents && (strcmp(contents, "x") == 0 || strcmp(contents, "t") == 0)) {
                            if (sd_bus_message_enter_container(reply, 'v', contents) > 0) {
                                if (contents[0] == 'x') {
                                    int64_t us = 0;
                                    if (sd_bus_message_read_basic(reply, 'x', &us) > 0 && us > 0) mp->dur_ms = us / 1000LL;
                                } else {
                                    uint64_t us = 0;
                                    if (sd_bus_message_read_basic(reply, 't', &us) > 0 && us > 0) mp->dur_ms = (int64_t)(us / 1000ULL);
                                }
                                sd_bus_message_exit_container(reply);
                            }
                        } else {
                            sd_bus_message_skip(reply, "v");
                        }
                    } else if (strcmp(key, "mpris:trackid") == 0) {
                        const char *contents = NULL;
                        char type = 0;
                        if (sd_bus_message_peek_type(reply, &type, &contents) > 0 &&
                            type == 'v' && contents && (strcmp(contents, "o") == 0 || strcmp(contents, "s") == 0)) {
                            if (sd_bus_message_enter_container(reply, 'v', contents) > 0) {
                                const char *tid = NULL;
                                if (sd_bus_message_read_basic(reply, contents[0], &tid) > 0 && tid) {
                                    snprintf(mp->track_id, sizeof(mp->track_id), "%.191s", tid);
                                }
                                sd_bus_message_exit_container(reply);
                            }
                        } else {
                            sd_bus_message_skip(reply, "v");
                        }
                    } else {
                        sd_bus_message_skip(reply, "v");
                    }
                }
                sd_bus_message_exit_container(reply);
            }
            sd_bus_message_exit_container(reply);
        }
        sd_bus_message_unref(reply);
    }

    if (mp->dur_ms > 0 && mp->pos_ms > mp->dur_ms) mp->pos_ms = mp->dur_ms;
    resolve_mpris_app_name(bus_name, identity, mp->app, sizeof(mp->app));
    norm_app_key(mp->app, mp->app_key, sizeof(mp->app_key));
    free(identity);
    return mp->title[0] != '\0' || strcmp(mp->status, "Playing") == 0;
}

static void refresh_mpris(AudioState *s) {
    s->nplayers = 0;
    if (!s->bus) return;
    char **names = NULL;
    if (sd_bus_list_names(s->bus, &names, NULL) < 0 || !names) return;
    for (char **p = names; *p && s->nplayers < MAX_PLAYERS; p++) {
        if (strncmp(*p, "org.mpris.MediaPlayer2.", 23) != 0) continue;
        if (strcmp(*p, "org.mpris.MediaPlayer2.playerctld") == 0) continue;
        MediaPlayer tmp;
        if (query_mpris_player(s->bus, *p, &tmp)) {
            s->players[s->nplayers++] = tmp;
        }
    }
    for (char **p = names; *p; p++) free(*p);
    free(names);
}

static int64_t media_current_pos_ms(const MediaPlayer *mp, double now_ms, bool dragging) {
    int64_t pos = mp->pos_ms;
    if (!dragging && strcmp(mp->status, "Playing") == 0 && now_ms > mp->pos_ref_ms) {
        pos += (int64_t)(now_ms - mp->pos_ref_ms);
    }
    if (pos < 0) pos = 0;
    if (mp->dur_ms > 0 && pos > mp->dur_ms) pos = mp->dur_ms;
    return pos;
}

static void format_mmss(int64_t ms, char *out, size_t sz) {
    if (ms < 0) ms = 0;
    int64_t sec = ms / 1000LL;
    if (sec > 359999LL) sec = 359999LL;
    unsigned int h = (unsigned int)(sec / 3600LL);
    unsigned int m = (unsigned int)((sec % 3600LL) / 60LL);
    unsigned int s = (unsigned int)(sec % 60LL);
    if (h > 0) snprintf(out, sz, "%u:%02u:%02u", h, m, s);
    else snprintf(out, sz, "%02u:%02u", m, s);
}

static void refresh_streams_and_cards(AudioState *s) {
    s->napps = 0;
    s->nrecs = 0;
    s->ncards = 0;
    if (!s->full) return;

    /* 1. Live PipeWire playback streams grouped per app (no unlabeled duplicate browser tabs) */
    FILE *fp = popen("LC_ALL=C pactl list sink-inputs 2>/dev/null", "r");
    if (fp) {
        int cur_id = -1, cur_sink = -1, cur_nid = -1;
        double cur_vol = 1.0;
        bool cur_muted = false, is_virtual = false;
        char app_name[96] = {0}, media_name[96] = {0}, node_name[128] = {0};
        char line[512];
        while (1) {
            bool eof = (fgets(line, sizeof(line), fp) == NULL);
            bool nb = (!eof && strncmp(line, "Sink Input #", 12) == 0);
            if ((eof || nb) && cur_id >= 0) {
                if (strncmp(node_name, "effect_output.pweq.", 19) == 0) {
                    const char *slug = node_name + 19;
                    for (int fi = 0; fi < s->nfmaps; fi++) {
                        if (strcmp(s->fmaps[fi].slug, slug) == 0) {
                            s->fmaps[fi].hw_sink_idx = cur_sink;
                        }
                    }
                } else if (!is_virtual) {
                    const char *lbl = app_name[0] ? app_name : (media_name[0] ? media_name : "Stream");
                    char akey[48];
                    norm_app_key(lbl, akey, sizeof(akey));
                    AppStream *existing = NULL;
                    for (int k = 0; k < s->napps; k++) {
                        if (strcmp(s->apps[k].app_key, akey) == 0) { existing = &s->apps[k]; break; }
                    }
                    if (existing) {
                        if (existing->nstreams < MAX_APP_STREAMS) {
                            int idx = existing->nstreams++;
                            existing->ids[idx] = cur_id;
                            existing->node_ids[idx] = cur_nid;
                            existing->raw_sinks[idx] = cur_sink;
                        }
                    } else if (s->napps < MAX_APPS) {
                        AppStream *a = &s->apps[s->napps++];
                        memset(a, 0, sizeof(*a));
                        a->ids[0] = cur_id;
                        a->node_ids[0] = cur_nid;
                        a->raw_sinks[0] = cur_sink;
                        a->nstreams = 1;
                        a->sink_idx = cur_sink;
                        a->vol = cur_vol;
                        a->muted = cur_muted;
                        a->mp_idx = -1;
                        snprintf(a->name, sizeof(a->name), "%.95s", lbl);
                        snprintf(a->app_key, sizeof(a->app_key), "%.47s", akey);
                    }
                }
                cur_id = -1; cur_sink = -1; cur_nid = -1; cur_vol = 1.0; cur_muted = false; is_virtual = false;
                app_name[0] = '\0'; media_name[0] = '\0'; node_name[0] = '\0';
            }
            if (eof) break;
            if (nb) cur_id = atoi(line + 12);
            else if (cur_id >= 0) {
                char *p = line;
                while (*p == '\t' || *p == ' ') p++;
                if (strncmp(p, "Sink: ", 6) == 0) cur_sink = atoi(p + 6);
                else if (strncmp(p, "Mute: yes", 9) == 0) cur_muted = true;
                else if (strncmp(p, "Volume: ", 8) == 0) cur_vol = parse_vol_pct(p);
                else if (strstr(p, "node.virtual = \"true\"") || strstr(p, "effect_output.pweq")) is_virtual = true;
                else if (strstr(p, "object.id = \"")) {
                    char *q = strchr(p, '"'); if (q) cur_nid = atoi(q + 1);
                } else if (strstr(p, "node.name = \"")) {
                    char *q = strchr(p, '"');
                    if (q) { q++; char *e = strchr(q, '"'); if (e) *e = '\0'; snprintf(node_name, sizeof(node_name), "%.127s", q); }
                } else if (strstr(p, "application.name = \"")) {
                    char *q = strchr(p, '"');
                    if (q) { q++; char *e = strchr(q, '"'); if (e) *e = '\0'; snprintf(app_name, sizeof(app_name), "%.95s", q); }
                } else if (strstr(p, "media.name = \"")) {
                    char *q = strchr(p, '"');
                    if (q) { q++; char *e = strchr(q, '"'); if (e) *e = '\0'; snprintf(media_name, sizeof(media_name), "%.95s", q); }
                }
            }
        }
        pclose(fp);
    }

    for (int i = 0; i < s->napps; i++) {
        if (s->apps[i].nstreams > 0) {
            s->apps[i].sink_idx = resolve_hw_sink_idx(s, s->apps[i].raw_sinks[0]);
        }
        for (int r = 0; r < s->nrules; r++) {
            if (strcmp(s->rules[r].app_key, s->apps[i].app_key) == 0 && s->rules[r].route_pw[0]) {
                s->apps[i].pinned = true;
                break;
            }
        }
    }

    /* 1b. Unify MPRIS players directly into Applications */
    for (int m = 0; m < s->nplayers; m++) {
        MediaPlayer *mp = &s->players[m];
        int match = -1;
        for (int a = 0; a < s->napps; a++) {
            if (s->apps[a].mp_idx < 0 && strcmp(s->apps[a].app_key, mp->app_key) == 0) {
                match = a;
                break;
            }
        }
        if (match >= 0) {
            s->apps[match].mp_idx = m;
        } else if (s->napps < MAX_APPS) {
            AppStream *a = &s->apps[s->napps++];
            memset(a, 0, sizeof(*a));
            a->nstreams = 0;
            a->mp_idx = m;
            a->sink_idx = default_sink_idx(s);
            a->vol = 1.0;
            a->muted = false;
            memcpy(a->name, mp->app, sizeof(a->name) - 1);
            a->name[sizeof(a->name) - 1] = '\0';
            memcpy(a->app_key, mp->app_key, sizeof(a->app_key) - 1);
            a->app_key[sizeof(a->app_key) - 1] = '\0';

            for (int r = 0; r < s->nrules; r++) {
                if (strcmp(s->rules[r].app_key, a->app_key) == 0) {
                    if (s->rules[r].route_pw[0]) {
                        int si = sink_idx_by_pw_name(s, s->rules[r].route_pw);
                        if (si >= 0) { a->sink_idx = si; a->pinned = true; }
                    }
                    if (s->rules[r].has_vol) a->vol = s->rules[r].vol;
                    if (s->rules[r].has_mute) a->muted = s->rules[r].muted;
                    break;
                }
            }
        }
    }

    /* 2. Recording apps (source-outputs) */
    fp = popen("LC_ALL=C pactl list source-outputs 2>/dev/null", "r");
    if (fp) {
        int cur_id = -1;
        bool cur_muted = false, skip = false;
        char app_name[96] = {0};
        char line[512];
        while (1) {
            bool eof = (fgets(line, sizeof(line), fp) == NULL);
            bool nb = (!eof && strncmp(line, "Source Output #", 15) == 0);
            if ((eof || nb) && cur_id >= 0) {
                if (!skip && app_name[0] && s->nrecs < MAX_APPS) {
                    RecStream *r = &s->recs[s->nrecs++];
                    r->id = cur_id; r->muted = cur_muted;
                    snprintf(r->name, sizeof(r->name), "%.95s", app_name);
                }
                cur_id = -1; cur_muted = false; skip = false; app_name[0] = '\0';
            }
            if (eof) break;
            if (nb) cur_id = atoi(line + 15);
            else if (cur_id >= 0) {
                if (strstr(line, "Mute: yes")) cur_muted = true;
                else if (strstr(line, "Peak detect") || strstr(line, "bluez_capture") || strstr(line, "pweq")) skip = true;
                else if (strstr(line, "application.name = \"")) {
                    char *q = strchr(line, '"');
                    if (q) { q++; char *e = strchr(q, '"'); if (e) *e = '\0'; snprintf(app_name, sizeof(app_name), "%.95s", q); }
                }
            }
        }
        pclose(fp);
    }

    /* 3. Hardware Cards & Profiles */
    fp = popen("LC_ALL=C pactl list cards 2>/dev/null", "r");
    if (fp) {
        AudioCard *cur = NULL;
        bool in_profs = false;
        char line[512];
        while (fgets(line, sizeof(line), fp)) {
            if (strncmp(line, "Card #", 6) == 0) {
                in_profs = false;
                if (s->ncards < MAX_CARDS) {
                    cur = &s->cards[s->ncards++];
                    memset(cur, 0, sizeof(*cur));
                } else cur = NULL;
                continue;
            }
            if (!cur) continue;
            if (strncmp(line, "\tProfiles:", 10) == 0) { in_profs = true; continue; }
            if (strncmp(line, "\tActive Profile: ", 17) == 0) {
                in_profs = false;
                char *v = line + 17; v[strcspn(v, "\r\n")] = '\0';
                snprintf(cur->active_prof, sizeof(cur->active_prof), "%.95s", v);
                continue;
            }
            if (line[0] == '\t' && line[1] != '\t') in_profs = false;

            if (strncmp(line, "\tName: ", 7) == 0) {
                char *v = line + 7; v[strcspn(v, "\r\n")] = '\0';
                snprintf(cur->name, sizeof(cur->name), "%.127s", v);
            } else if (strstr(line, "device.description = \"")) {
                char *q = strchr(line, '"');
                if (q) {
                    q++; char *e = strchr(q, '"'); if (e) *e = '\0';
                    snprintf(cur->desc, sizeof(cur->desc), "%.95s", q);
                    clean_device_name(cur->desc);
                }
            } else if (in_profs && strncmp(line, "\t\t", 2) == 0 && cur->nprofs < MAX_PROFS) {
                if (strstr(line, "available: no")) continue;
                char *p = line + 2;
                char *col = strstr(p, ": ");
                if (!col) continue;
                *col = '\0';
                char *dsc = col + 2;
                dsc[strcspn(dsc, "\r\n")] = '\0';
                if (strstr(p, "-cvsd") || strstr(p, "bap-")) continue;
                snprintf(cur->prof_names[cur->nprofs], 96, "%.95s", p);
                shorten_profile_desc(dsc, cur->prof_descs[cur->nprofs], 96);
                cur->nprofs++;
            }
        }
        pclose(fp);
    }
}

static const char *sink_name_for_idx(const AudioState *s, int sink_idx) {
    for (int i = 0; i < s->nsinks; i++) {
        if (s->sinks[i].idx == sink_idx) return s->sinks[i].name;
    }
    for (int i = 0; i < s->nsinks; i++) if (s->sinks[i].is_default) return s->sinks[i].name;
    return "Default";
}

static const char *current_sink_name(const AudioState *s) {
    for (int i = 0; i < s->nsinks; i++) if (s->sinks[i].is_default) return s->sinks[i].name;
    return s->nsinks > 0 ? s->sinks[0].name : "Default";
}

static int total_kb_rows(const AudioState *s) {
    if (!s->full) return s->nsinks;
    if (s->tab == 0) return s->nsinks + s->nsources;
    return 0;
}

static double calc_devices_h(const AudioState *s) {
    double h = 12.0; /* top padding below header hairline */
    /* Output: section header + slider + rows */
    int ns = s->nsinks > 0 ? s->nsinks : 1;
    h += 22.0 + 30.0 + ns * (ROW_H + 2.0);
    /* Hairline + Input */
    int nsrc = s->nsources > 0 ? s->nsources : 1;
    h += 10.0 + 1.0 + 12.0 + 22.0 + 30.0 + nsrc * (ROW_H + 2.0);
    /* Hairline + Profiles */
    if (s->ncards > 0) {
        h += 10.0 + 1.0 + 12.0 + 22.0 + s->ncards * (PROF_H + 2.0);
    }
    return h + 14.0;
}

static double calc_apps_h(const AudioState *s) {
    double h = 0.0;
    if (s->napps == 0) {
        h += 48.0;
    } else {
        for (int i = 0; i < s->napps; i++) {
            if (i > 0) h += 1.0;
            const AppStream *a = &s->apps[i];
            if (a->mp_idx >= 0 && a->mp_idx < s->nplayers) {
                h += (s->players[a->mp_idx].dur_ms > 0) ? APP_MP_SEEK_H : APP_MP_LIVE_H;
            } else {
                h += APP_PLAIN_H;
            }
        }
    }
    if (s->nrecs > 0) {
        h += 1.0 + 18.0 + 22.0 + s->nrecs * REC_H + 14.0;
    }
    return h;
}

static void sync_size(WlCard *card, AudioState *s) {
    card->anchor = s->full ? WL_ANCHOR_CENTER : WL_ANCHOR_TOP_CURSOR;
    double w = s->full ? FULL_W : COMPACT_W;
    double card_h;

    if (!s->full) {
        double bh = 32.0; /* output slider + breathing gap */
        int ns = s->nsinks > 0 ? s->nsinks : 1;
        bh += ns * (ROW_H + 2.0);
        if (s->nplayers > 0) {
            bh += 12.0 + 1.0; /* breathing gap + divider */
            for (int i = 0; i < s->nplayers; i++) {
                double ph = (s->players[i].dur_ms > 0) ? 68.0 : 44.0;
                if (i > 0) bh += 1.0;
                bh += ph;
            }
        } else {
            bh += 8.0;
        }
        s->content_h = bh;
        s->body_y = PAD_TOP + HDR_H + 6.0;
        double ideal_h = s->body_y + bh;
        card_h = ideal_h > MAX_CARD_H ? MAX_CARD_H : ideal_h;
        s->body_h = card_h - s->body_y;
    } else {
        double dev_h = calc_devices_h(s);
        double app_h = calc_apps_h(s);
        /* Keep centered modal height steady across Devices <-> Apps tab switches (no jumping!) */
        double steady_bh = fmax(dev_h, app_h);
        if (steady_bh < 220.0) steady_bh = 220.0;
        s->content_h = (s->tab == 0) ? dev_h : app_h;
        s->body_y = PAD_TOP + HDR_H + 10.0;
        double ideal_h = s->body_y + steady_bh;
        card_h = ideal_h > MAX_CARD_H ? MAX_CARD_H : ideal_h;
        s->body_h = card_h - s->body_y;
    }

    s->max_scroll = (s->content_h > s->body_h) ? (s->content_h - s->body_h) : 0.0;
    if (s->scroll_y > s->max_scroll) s->scroll_y = s->max_scroll;
    if (s->scroll_y < 0.0) s->scroll_y = 0.0;

    int tot = total_kb_rows(s);
    if (s->kb_idx >= tot) s->kb_idx = tot - 1;
    wl_card_set_size(card, w, card_h);
}

static void set_wpctl_vol(const char *target, double vol, bool unmute) {
    if (unmute) {
        char *mu[] = { "wpctl", "set-mute", (char *)target, "0", NULL };
        run_wait(mu);
    }
    char vbuf[16];
    snprintf(vbuf, sizeof(vbuf), "%.2f", vol);
    char *argv[] = { "wpctl", "set-volume", "-l", "1.5", (char *)target, vbuf, NULL };
    run_wait(argv);
}

static void sync_default_sink_vol_cache(AudioState *s, double vol, bool muted) {
    for (int i = 0; i < s->nsinks; i++) {
        if (s->sinks[i].is_default) { s->sinks[i].vol = vol; s->sinks[i].muted = muted; }
    }
}

static void sync_default_src_vol_cache(AudioState *s, double vol, bool muted) {
    for (int i = 0; i < s->nsources; i++) {
        if (s->sources[i].is_default) { s->sources[i].vol = vol; s->sources[i].muted = muted; }
    }
}

static void set_app_vol(const AppStream *a, double vol, bool unmute) {
    char vb[16];
    snprintf(vb, sizeof(vb), "%.2f", vol);
    save_app_meta("vol", a->app_key, vb);
    if (unmute) save_app_meta("mute", a->app_key, "false");
    for (int k = 0; k < a->nstreams; k++) {
        if (a->ids[k] >= 0) {
            char idb[16], pct[16];
            snprintf(idb, sizeof(idb), "%d", a->ids[k]);
            if (unmute) {
                char *mu[] = { "pactl", "set-sink-input-mute", idb, "0", NULL };
                run_wait(mu);
            }
            snprintf(pct, sizeof(pct), "%d%%", (int)llround(vol * 100.0));
            char *argv[] = { "pactl", "set-sink-input-volume", idb, pct, NULL };
            run_wait(argv);
        }
    }
}

static void close_dropdown(AudioState *s) {
    s->dd_kind = DD_NONE;
    s->dd_target = -1;
    s->dd_hov = -1;
}

static void open_dropdown(WlCard *card, AudioState *s, DropdownKind kind, int target,
                          double anchor_x, double anchor_y, double anchor_h, double min_w, int nitems) {
    if (s->dd_kind == kind && s->dd_target == target) {
        close_dropdown(s);
        return;
    }
    s->dd_kind = kind;
    s->dd_target = target;
    s->dd_nitems = nitems;
    s->dd_hov = -1;
    double px = card_pad_x(s);
    s->dd_w = min_w < 192.0 ? 192.0 : min_w;
    if (s->dd_w > card->card_w - 2.0 * px) s->dd_w = card->card_w - 2.0 * px;
    s->dd_h = nitems * DD_ROW_H + 8.0;
    s->dd_x = anchor_x;
    if (s->dd_x + s->dd_w > card->card_w - px) s->dd_x = card->card_w - px - s->dd_w;
    if (s->dd_x < px) s->dd_x = px;

    double below = anchor_y + anchor_h + 4.0;
    if (below + s->dd_h <= card->card_h - 6.0) s->dd_y = below;
    else s->dd_y = fmax(s->body_y + 2.0, anchor_y - s->dd_h - 4.0);
}

static void cb_before_loop(WlCard *card, void *ud) {
    AudioState *s = (AudioState *)ud;
    s->app_vol_dirty = -1;
    if (!s->bus) (void)sd_bus_open_user(&s->bus);
    refresh_audio_nodes(s);
    refresh_mpris(s);
    refresh_streams_and_cards(s);
    sync_size(card, s);
    card->tick_ms = 500;
}

static void flush_pending_vol(WlCard *card, AudioState *s) {
    double now = wl_now_ms();
    if (s->sink_vol_dirty) {
        s->sink_vol_dirty = false;
        set_wpctl_vol("@DEFAULT_AUDIO_SINK@", s->sink_vol, !s->sink_muted && s->sink_vol > 0.005);
        s->last_cmd_ms = wl_now_ms();
        s->last_user_vol_ms = s->last_cmd_ms;
    }
    if (s->src_vol_dirty) {
        s->src_vol_dirty = false;
        set_wpctl_vol("@DEFAULT_AUDIO_SOURCE@", s->src_vol, !s->src_muted && s->src_vol > 0.005);
        s->last_cmd_ms = wl_now_ms();
        s->last_user_vol_ms = s->last_cmd_ms;
    }
    if (s->app_vol_dirty >= 0 && s->app_vol_dirty < s->napps) {
        int idx = s->app_vol_dirty;
        s->app_vol_dirty = -1;
        set_app_vol(&s->apps[idx], s->apps[idx].vol, !s->apps[idx].muted && s->apps[idx].vol > 0.005);
        s->last_cmd_ms = wl_now_ms();
        s->last_user_vol_ms = s->last_cmd_ms;
    }
    (void)now;
    card->tick_ms = 500;
}

static void cb_tick(WlCard *card, void *ud) {
    AudioState *s = (AudioState *)ud;
    double now = wl_now_ms();
    if ((s->sink_vol_dirty || s->src_vol_dirty || s->app_vol_dirty >= 0) && now - s->last_cmd_ms >= 55.0) {
        flush_pending_vol(card, s);
        return;
    }
    if (s->drag_target != 0 || s->dd_kind != DD_NONE) return;
    bool redraw = false;

    if (s->media_refresh_at_ms > 0.0 && now >= s->media_refresh_at_ms) {
        s->media_refresh_at_ms = 0.0;
        int prev_n = s->nplayers, prev_a = s->napps;
        refresh_audio_nodes(s);
        refresh_mpris(s);
        if (s->full) refresh_streams_and_cards(s);
        if (s->nplayers != prev_n || s->napps != prev_a) sync_size(card, s);
        redraw = true;
    } else if (++s->tick_count % 5 == 0 && s->nplayers > 0) {
        refresh_mpris(s);
        redraw = true;
    } else if (s->nplayers > 0) {
        /* Smooth local 1-2 Hz timeline advance while playing — zero D-Bus calls */
        for (int i = 0; i < s->nplayers; i++) {
            if (strcmp(s->players[i].status, "Playing") == 0 && s->players[i].dur_ms > 0) {
                redraw = true;
                break;
            }
        }
    }

    if (now - s->last_user_vol_ms >= 900.0) {
        FILE *fp = popen("wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null", "r");
        if (fp) {
            char line[128] = {0};
            double v = s->sink_vol; bool m = s->sink_muted;
            if (fgets(line, sizeof(line), fp)) {
                sscanf(line, "Volume: %lf", &v);
                m = (strstr(line, "MUTED") != NULL);
            }
            pclose(fp);
            if (fabs(v - s->sink_vol) > 0.008 || m != s->sink_muted) {
                s->sink_vol = v; s->sink_muted = m;
                sync_default_sink_vol_cache(s, v, m);
                redraw = true;
            }
        }
    }
    if (redraw) wl_card_redraw(card);
}

static void draw_full_hairline(WlCard *card, cairo_t *cr, double y) {
    double py = floor(y) + 0.5;
    cairo_save(cr);
    wl_set_color(cr, card->theme.border);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, 1.0, py);
    cairo_line_to(cr, card->card_w - 1.0, py);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static void draw_inset_hairline(WlCard *card, cairo_t *cr, double x, double y, double w) {
    double py = floor(y) + 0.5;
    cairo_save(cr);
    wl_set_color(cr, card->theme.surface_hover);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, x, py);
    cairo_line_to(cr, x + w, py);
    cairo_stroke(cr);
    cairo_restore(cr);
}

/* Monochrome 2px hairline timeline seekbar (expands to 3px + white scrub dot on hover/drag) */
static void draw_seekbar(WlCard *card, cairo_t *cr, MediaPlayer *mp,
                         double x, double cy, double w, bool playing, bool hot, double now_ms, bool dragging) {
    const WlTheme *t = &card->theme;
    int64_t pos = media_current_pos_ms(mp, now_ms, dragging);
    int64_t dur = mp->dur_ms;
    double frac = (dur > 0) ? ((double)pos / (double)dur) : 0.0;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;

    char t_cur[16], t_tot[16];
    format_mmss(pos, t_cur, sizeof(t_cur));
    format_mmss(dur, t_tot, sizeof(t_tot));

    WlColor c_cur = playing ? (WlColor){ 0xa1/255.0, 0xa1/255.0, 0xaa/255.0, 1.0 } : t->muted;
    wl_draw_text(card, cr, t_cur, x, cy, 9.5, false, c_cur, WL_ALIGN_LEFT);
    wl_draw_text(card, cr, t_tot, x + w, cy, 9.5, false, t->muted, WL_ALIGN_RIGHT);

    double lbl_w = (dur >= 3600000LL) ? 50.0 : 40.0;
    double bx = x + lbl_w;
    double bw = w - 2.0 * lbl_w;
    if (bw < 24.0) bw = 24.0;
    mp->seek_x = bx;
    mp->seek_w = bw;
    mp->seek_y = cy - 9.0;
    mp->seek_h = 18.0;

    bool show_hot = hot && mp->can_seek;
    double th = show_hot ? 3.0 : 2.0;
    double r = th * 0.5;
    wl_rounded_rect(cr, bx, cy - r, bw, th, r);
    wl_set_color(cr, t->border);
    cairo_fill(cr);

    double fw = bw * frac;
    if (fw > 1.0) {
        WlColor fill = playing
            ? (WlColor){ 0xd4/255.0, 0xd4/255.0, 0xd8/255.0, 1.0 }
            : (WlColor){ 0x52/255.0, 0x52/255.0, 0x5b/255.0, 1.0 };
        wl_rounded_rect(cr, bx, cy - r, fw, th, r);
        wl_set_color(cr, fill);
        cairo_fill(cr);
    }
    if (show_hot) {
        wl_draw_dot(cr, bx + fw, cy, 3.6, t->fg_bright);
    }
}

static void draw_media_btn_honest(WlCard *card, cairo_t *cr, const char *glyph,
                                  double x, double y, double gsize, bool enabled, bool hovered, bool active) {
    const WlTheme *t = &card->theme;
    if (!enabled) {
        WlColor dis = { 0x3f/255.0, 0x3f/255.0, 0x46/255.0, 1.0 };
        wl_draw_icon(card, cr, glyph, x + BTN_SZ * 0.5, y + BTN_SZ * 0.5, gsize, false, dis);
        return;
    }
    if (hovered) {
        wl_rounded_rect(cr, x, y, BTN_SZ, BTN_SZ, t->inner_radius);
        wl_set_color(cr, t->surface_hover);
        cairo_fill(cr);
    }
    WlColor col = active ? t->accent : (hovered ? t->fg_bright : t->fg);
    wl_draw_icon(card, cr, glyph, x + BTN_SZ * 0.5, y + BTN_SZ * 0.5, gsize, false, col);
}

/* Invariant 2-row NowPlaying atom (identical across Topbar Popover and Centered Modal Apps) */
static double draw_now_playing_atom(WlCard *card, cairo_t *cr, MediaPlayer *mp, int mp_idx,
                                    AudioState *s, double x, double cy_title, double w, double now_ms) {
    const WlTheme *t = &card->theme;
    bool playing = (strcmp(mp->status, "Playing") == 0);
    bool prev_en = mp->can_prev || mp->can_seek;
    bool next_en = mp->can_next;

    mp->row_y  = cy_title - 13.0;
    mp->next_x = x + w - BTN_SZ;
    mp->play_x = mp->next_x - MEDIA_BTN_STEP;
    mp->prev_x = mp->play_x - MEDIA_BTN_STEP;
    double my0 = cy_title - BTN_SZ * 0.5;
    bool r_hov = (s->hov_media_idx == mp_idx);

    draw_media_btn_honest(card, cr, "󰒮", mp->prev_x, my0, 13.0, prev_en, r_hov && s->hov_media_btn == 1, false);
    draw_media_btn_honest(card, cr, playing ? "󰏤" : "󰐊", mp->play_x, my0, 13.5, true, r_hov && s->hov_media_btn == 2, playing);
    draw_media_btn_honest(card, cr, "󰒭", mp->next_x, my0, 13.0, next_en, r_hov && s->hov_media_btn == 3, false);

    if (playing) wl_draw_dot(cr, x + 4.0, cy_title, 2.5, t->accent);
    char mtxt[256];
    if (mp->artist[0]) snprintf(mtxt, sizeof(mtxt), "%.127s — %.95s", mp->title, mp->artist);
    else snprintf(mtxt, sizeof(mtxt), "%.127s", mp->title[0] ? mp->title : (playing ? "Playing" : "Paused"));
    double tx = playing ? (x + 15.0) : x;
    wl_draw_text_ellipsis(card, cr, mtxt, tx, cy_title, mp->prev_x - tx - 10.0,
                          11.0, false, playing ? t->fg : t->muted);

    if (mp->dur_ms > 0) {
        double cy_seek = cy_title + 24.0;
        bool sk_drag = (s->drag_target == 200 + mp_idx);
        bool sk_hot  = (s->hov_seek_idx == mp_idx || sk_drag);
        draw_seekbar(card, cr, mp, x, cy_seek, w, playing, sk_hot, now_ms, sk_drag);
        return cy_seek + 23.0;
    }
    mp->seek_w = 0.0;
    return cy_title + 23.0;
}

static void draw_dropdown(WlCard *card, cairo_t *cr, AudioState *s) {
    if (s->dd_kind == DD_NONE || s->dd_nitems <= 0) return;
    const WlTheme *t = &card->theme;

    wl_rounded_rect(cr, s->dd_x, s->dd_y, s->dd_w, s->dd_h, 8.0);
    wl_set_color(cr, t->bg);
    cairo_fill(cr);

    wl_rounded_rect(cr, s->dd_x + 0.5, s->dd_y + 0.5, s->dd_w - 1.0, s->dd_h - 1.0, 7.5);
    wl_set_color(cr, t->border);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    double iy = s->dd_y + 4.0;
    for (int i = 0; i < s->dd_nitems; i++) {
        bool hot = (s->dd_hov == i);
        bool active = false;
        char lbl[128] = {0};

        if (s->dd_kind == DD_APP_SINK && s->dd_target >= 0 && s->dd_target < s->napps) {
            AppStream *a = &s->apps[s->dd_target];
            if (i == 0) {
                snprintf(lbl, sizeof(lbl), "Default (%s)", current_sink_name(s));
                active = !a->pinned;
            } else if (i - 1 < s->nsinks) {
                snprintf(lbl, sizeof(lbl), "%s", s->sinks[i - 1].name);
                active = (a->pinned && a->sink_idx == s->sinks[i - 1].idx);
            }
        } else if (s->dd_kind == DD_CARD_PROF && s->dd_target >= 0 && s->dd_target < s->ncards) {
            AudioCard *c = &s->cards[s->dd_target];
            if (i < c->nprofs) {
                snprintf(lbl, sizeof(lbl), "%s", c->prof_descs[i]);
                active = (strcmp(c->prof_names[i], c->active_prof) == 0);
            }
        }

        if (hot) wl_draw_row_bg(card, cr, s->dd_x + 4.0, iy, s->dd_w - 8.0, DD_ROW_H, true);
        double cy = iy + DD_ROW_H * 0.5;
        wl_draw_status_dot(card, cr, s->dd_x + 14.0, cy, active);
        wl_draw_text_ellipsis(card, cr, lbl, s->dd_x + 26.0, cy, s->dd_w - 36.0, 11.0, active,
                              (active || hot) ? t->fg_bright : t->fg);
        iy += DD_ROW_H;
    }
}

static void draw_device_row(WlCard *card, cairo_t *cr, AudioNode *n, double x, double y, double w,
                            bool hot, bool is_src, bool mu_hov) {
    const WlTheme *t = &card->theme;
    wl_draw_row_bg(card, cr, x, y, w, ROW_H, hot);
    double cy = y + ROW_H * 0.5;

    /* Left dot marks CURRENT active device (left-click switches) */
    if (n->is_default) {
        wl_draw_dot(cr, x + 11.0, cy, 2.7, t->fg_bright);
    }

    bool show_mute = (hot || n->muted);
    bool show_pin = n->is_cfg_default;

    double right_pad = 10.0;
    if (show_mute) right_pad += 24.0;
    if (show_pin) right_pad += 22.0;

    wl_draw_text_ellipsis(card, cr, n->name, x + 24.0, cy, w - 24.0 - right_pad, 12.0, n->is_default,
                          n->muted ? t->muted : ((n->is_default || hot) ? t->fg_bright : t->fg));

    /* Single quiet right pin marks SAVED persistent default (right-click moves; zero hover duplicates!) */
    if (show_pin) {
        double pin_x = show_mute ? (x + w - 34.0) : (x + w - 13.0);
        wl_draw_icon(card, cr, "󰐃", pin_x, cy, 12.0, false, t->muted);
    }

    if (show_mute) {
        const char *ic = is_src ? (n->muted ? "󰍭" : "󰍬") : (n->muted ? "󰖁" : "󰕾");
        wl_draw_icon(card, cr, ic, x + w - 13.0, cy, 12.5, false,
                     mu_hov ? t->accent : (n->muted ? t->warn : t->muted));
    }
}

static void cb_draw(WlCard *card, cairo_t *cr, void *ud) {
    AudioState *s = (AudioState *)ud;
    const WlTheme *t = &card->theme;
    double px = card_pad_x(s);
    double x = px, w = card->card_w - 2.0 * px;
    double hy = PAD_TOP + HDR_H * 0.5;
    double now_ms = wl_now_ms();

    /* Reset player hitboxes for current view */
    for (int i = 0; i < s->nplayers; i++) {
        s->players[i].row_y = -1e6;
        s->players[i].seek_w = 0.0;
    }

    /* ---- Header ---- */
    s->mode_x = x + w - BTN_SZ;
    s->eq_x   = s->mode_x - BTN_SZ - 2.0;
    s->mode_y = s->eq_y = hy - BTN_SZ * 0.5;

    if (!s->full) {
        wl_draw_text(card, cr, "Audio", x, hy, 12.5, true, t->fg_bright, WL_ALIGN_LEFT);
        char pct[16];
        if (s->sink_muted) snprintf(pct, sizeof(pct), "muted");
        else snprintf(pct, sizeof(pct), "%d%%", (int)llround(s->sink_vol * 100.0));
        WlColor pcol = s->sink_muted ? t->muted : (s->sink_vol > 1.005 ? t->accent : t->fg);
        wl_draw_text(card, cr, pct, s->eq_x - 8.0, hy, 11.5, !s->sink_muted, pcol, WL_ALIGN_RIGHT);
    } else {
        /* Flat Void Rose tabs matching Waybar #workspaces & syspick presets (zero outer pill, zero underline) */
        double th = 24.0, ty = hy - th * 0.5;
        s->tab_dev_x = x; s->tab_dev_y = ty; s->tab_dev_w = 72.0; s->tab_dev_h = th;
        s->tab_app_x = x + 76.0; s->tab_app_y = ty; s->tab_app_w = 56.0; s->tab_app_h = th;

        bool d_act = (s->tab == 0), d_hot = (s->hov_tab == 0);
        if (d_act || d_hot) {
            wl_rounded_rect(cr, s->tab_dev_x, ty, s->tab_dev_w, th, t->inner_radius);
            wl_set_color(cr, t->surface_hover);
            cairo_fill(cr);
        }
        wl_draw_text(card, cr, "Devices", s->tab_dev_x + s->tab_dev_w * 0.5, hy, 12.0, d_act,
                     (d_act || d_hot) ? t->fg_bright : t->muted, WL_ALIGN_CENTER);

        bool a_act = (s->tab == 1), a_hot = (s->hov_tab == 1);
        if (a_act || a_hot) {
            wl_rounded_rect(cr, s->tab_app_x, ty, s->tab_app_w, th, t->inner_radius);
            wl_set_color(cr, t->surface_hover);
            cairo_fill(cr);
        }
        wl_draw_text(card, cr, "Apps", s->tab_app_x + s->tab_app_w * 0.5, hy, 12.0, a_act,
                     (a_act || a_hot) ? t->fg_bright : t->muted, WL_ALIGN_CENTER);

        draw_full_hairline(card, cr, s->body_y - 1.0);
    }

    wl_draw_icon_btn(card, cr, "󰺢", s->eq_x, s->eq_y, BTN_SZ, 13.0, s->hov_eq, false);
    wl_draw_icon_btn(card, cr, s->full ? "󰊔" : "󰊓", s->mode_x, s->mode_y, BTN_SZ, 12.5, s->hov_mode, false);

    /* ---- Scrollable body ---- */
    cairo_save(cr);
    cairo_rectangle(cr, 1.0, s->body_y, card->card_w - 2.0, s->body_h + 2.0);
    cairo_clip(cr);

    double y = s->body_y - s->scroll_y;

    if (!s->full) {
        /* ==== 1 · COMPACT TOPBAR POPOVER (356px) ==== */
        s->sink_mu_x = x - 5.0; s->sink_mu_y = y; s->sink_mu_w = 24.0; s->sink_mu_h = 24.0;
        wl_draw_row_bg(card, cr, s->sink_mu_x, s->sink_mu_y, s->sink_mu_w, s->sink_mu_h, s->hov_sink_mu);
        const char *vi = s->sink_muted ? "󰖁" : (s->sink_vol > 0.5 ? "󰕾" : (s->sink_vol > 0.01 ? "󰖀" : "󰕿"));
        wl_draw_icon(card, cr, vi, s->sink_mu_x + 12.0, y + 12.0, 13.0, false, s->sink_muted ? t->muted : t->fg_bright);

        s->sink_sl_x = x + 22.0; s->sink_sl_y = y; s->sink_sl_w = w - 22.0; s->sink_sl_h = 24.0;
        wl_draw_slider(card, cr, s->sink_sl_x, s->sink_sl_y, s->sink_sl_w, s->sink_sl_h,
                       s->sink_vol > 1.0 ? 1.0 : s->sink_vol, s->sink_muted,
                       s->hov_sink_sl || s->drag_target == 1);
        y += 32.0;

        if (s->nsinks == 0) {
            wl_draw_text(card, cr, "No output devices", x + 10.0, y + ROW_H * 0.5, 12.0, false, t->muted, WL_ALIGN_LEFT);
            y += ROW_H + 2.0;
        } else {
            for (int i = 0; i < s->nsinks; i++) {
                s->sink_row_y[i] = y;
                bool hot = (s->hov_sink == i || s->kb_idx == i);
                draw_device_row(card, cr, &s->sinks[i], x, y, w, hot, false, s->hov_sink_mu_i == i);
                y += ROW_H + 2.0;
            }
        }

        if (s->nplayers > 0) {
            y += 12.0;
            draw_full_hairline(card, cr, y);
            y += 1.0;
            for (int i = 0; i < s->nplayers; i++) {
                if (i > 0) {
                    draw_inset_hairline(card, cr, x, y, w);
                    y += 1.0;
                }
                double next_y = draw_now_playing_atom(card, cr, &s->players[i], i, s, x, y + 22.0, w, now_ms);
                y = (i + 1 < s->nplayers) ? (next_y - 3.0) : next_y;
            }
        }
    } else if (s->tab == 0) {
        /* ==== FULL MODE · TAB 0: DEVICES ==== */
        y += 12.0;

        /* Output */
        double ohy = y + 9.0;
        wl_draw_text(card, cr, "Output", x + 2.0, ohy, 12.0, true, t->fg_bright, WL_ALIGN_LEFT);
        char pct[16];
        if (s->sink_muted) snprintf(pct, sizeof(pct), "muted");
        else snprintf(pct, sizeof(pct), "%d%%", (int)llround(s->sink_vol * 100.0));
        wl_draw_text(card, cr, pct, x + w - 2.0, ohy, 11.5, !s->sink_muted,
                     s->sink_muted ? t->muted : (s->sink_vol > 1.005 ? t->accent : t->fg), WL_ALIGN_RIGHT);
        y += 22.0;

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
                bool hot = (s->hov_sink == i || s->kb_idx == i);
                draw_device_row(card, cr, &s->sinks[i], x, y, w, hot, false, s->hov_sink_mu_i == i);
                y += ROW_H + 2.0;
            }
        }

        /* Input */
        y += 10.0;
        draw_full_hairline(card, cr, y);
        y += 13.0;

        double ihy = y + 9.0;
        wl_draw_text(card, cr, "Input", x + 2.0, ihy, 12.0, true, t->fg_bright, WL_ALIGN_LEFT);
        if (s->src_muted) snprintf(pct, sizeof(pct), "muted");
        else snprintf(pct, sizeof(pct), "%d%%", (int)llround(s->src_vol * 100.0));
        wl_draw_text(card, cr, pct, x + w - 2.0, ihy, 11.5, !s->src_muted,
                     s->src_muted ? t->muted : (s->src_vol > 1.005 ? t->accent : t->fg), WL_ALIGN_RIGHT);
        y += 22.0;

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
                bool hot = (s->hov_src == i || s->kb_idx == s->nsinks + i);
                draw_device_row(card, cr, &s->sources[i], x, y, w, hot, true, s->hov_src_mu_i == i);
                y += ROW_H + 2.0;
            }
        }

        /* Profiles */
        if (s->ncards > 0) {
            y += 10.0;
            draw_full_hairline(card, cr, y);
            y += 13.0;
            wl_draw_text(card, cr, "Profiles", x + 2.0, y + 9.0, 12.0, true, t->fg_bright, WL_ALIGN_LEFT);
            y += 22.0;
            for (int i = 0; i < s->ncards; i++) {
                AudioCard *c = &s->cards[i];
                c->row_y = y;
                bool hot = (s->hov_card == i);
                bool dd_open = (s->dd_kind == DD_CARD_PROF && s->dd_target == i);
                wl_draw_row_bg(card, cr, x, y, w, PROF_H, hot || dd_open);
                double cy = y + PROF_H * 0.5;
                bool is_off = (strcmp(c->active_prof, "off") == 0);
                wl_draw_text_ellipsis(card, cr, c->desc[0] ? c->desc : c->name, x + 8.0, cy, w - 168.0, 11.5, false,
                                      is_off ? t->muted : ((hot || dd_open) ? t->fg_bright : t->fg));

                const char *pd = is_off ? "Off" : c->active_prof;
                for (int j = 0; j < c->nprofs; j++) {
                    if (strcmp(c->prof_names[j], c->active_prof) == 0) { pd = c->prof_descs[j]; break; }
                }
                c->chip_w = 152.0; c->chip_h = 22.0;
                c->chip_x = x + w - c->chip_w; c->chip_y = cy - 11.0;
                wl_draw_text(card, cr, pd, x + w - 22.0, cy, 11.0, false,
                             is_off ? t->muted : ((hot || dd_open) ? t->fg_bright : t->fg), WL_ALIGN_RIGHT);
                wl_draw_icon(card, cr, dd_open ? "󰅃" : "󰅀", x + w - 10.0, cy, 10.5, false, t->muted);
                y += PROF_H + 2.0;
            }
        }
    } else {
        /* ==== 2 · FULL MODE · TAB 1: APPS (Design 1 Quiet Sandwich + Invariant NowPlaying) ==== */
        if (s->napps == 0) {
            wl_draw_text(card, cr, "No active apps", x, y + 24.0, 12.0, false, t->muted, WL_ALIGN_LEFT);
            y += 48.0;
        } else {
            double app_col = 94.0;
            double rt_col  = 106.0;
            double gap_l   = 22.0;
            double gap_r   = 26.0;
            double mid_x   = x + app_col + gap_l;
            double mid_w   = w - app_col - rt_col - gap_l - gap_r;

            for (int i = 0; i < s->napps; i++) {
                if (i > 0) {
                    draw_full_hairline(card, cr, y);
                    y += 1.0;
                }
                AppStream *a = &s->apps[i];
                a->block_y = y;
                bool has_mp = (a->mp_idx >= 0 && a->mp_idx < s->nplayers);

                /* Row 1: 3 calm aligned columns — [App Name] · [󰕾 slider] · [Route ⌄ | live %] */
                double r1y = y + 24.0;
                wl_draw_text_ellipsis(card, cr, a->name, x, r1y, app_col, 12.0, true,
                                      a->muted ? t->muted : t->fg_bright);

                a->mu_x = mid_x - 5.0; a->mu_y = r1y - 12.0; a->mu_w = 24.0; a->mu_h = 24.0;
                wl_draw_row_bg(card, cr, a->mu_x, a->mu_y, a->mu_w, a->mu_h, s->hov_app_mu == i);
                wl_draw_icon(card, cr, a->muted ? "󰖁" : "󰕾", a->mu_x + 12.0, r1y, 12.0, false,
                             a->muted ? t->muted : t->fg);

                bool sl_hot = (s->hov_app_sl == i || s->drag_target == 100 + i);
                a->sl_x = mid_x + 20.0; a->sl_y = r1y - 12.0; a->sl_w = mid_w - 20.0; a->sl_h = 24.0;
                wl_draw_slider(card, cr, a->sl_x, a->sl_y, a->sl_w, a->sl_h,
                               a->vol > 1.0 ? 1.0 : a->vol, a->muted, sl_hot);

                a->rt_w = rt_col + 10.0; a->rt_h = 24.0;
                a->rt_x = x + w - a->rt_w; a->rt_y = r1y - 12.0;

                if (sl_hot) {
                    char ap[16];
                    if (a->muted) snprintf(ap, sizeof(ap), "muted");
                    else snprintf(ap, sizeof(ap), "%d%%", (int)llround(a->vol * 100.0));
                    wl_draw_text(card, cr, ap, x + w, r1y, 11.0, !a->muted,
                                 a->muted ? t->muted : (a->vol > 1.005 ? t->accent : t->fg_bright),
                                 WL_ALIGN_RIGHT);
                } else {
                    const char *sname = sink_name_for_idx(s, a->sink_idx);
                    bool dd_open = (s->dd_kind == DD_APP_SINK && s->dd_target == i);
                    bool rt_hot = (s->hov_app_rt == i || dd_open);
                    if (rt_hot) {
                        wl_draw_row_bg(card, cr, a->rt_x, a->rt_y, a->rt_w, a->rt_h, true);
                    }
                    double max_sw = rt_col - 14.0;
                    /* Right-aligned ellipsized sink name + quiet chevron (never bold, never fights app name) */
                    char rbuf[96];
                    snprintf(rbuf, sizeof(rbuf), "%.95s", sname);
                    wl_select_font(card, cr, 10.5, false);
                    cairo_text_extents_t re;
                    cairo_text_extents(cr, rbuf, &re);
                    if (re.x_advance > max_sw) {
                        size_t len = strlen(rbuf);
                        while (len > 2) {
                            len--;
                            while (len > 0 && (((unsigned char)rbuf[len] & 0xc0) == 0x80)) len--;
                            char tmp[104];
                            snprintf(tmp, sizeof(tmp), "%.*s…", (int)len, rbuf);
                            cairo_text_extents(cr, tmp, &re);
                            if (re.x_advance <= max_sw) { snprintf(rbuf, sizeof(rbuf), "%.95s", tmp); break; }
                        }
                    }
                    WlColor rcol = rt_hot ? t->fg_bright : (a->pinned ? t->fg : t->muted);
                    wl_draw_text(card, cr, rbuf, x + w - 14.0, r1y, 10.5, false, rcol, WL_ALIGN_RIGHT);
                    wl_draw_icon(card, cr, dd_open ? "󰅃" : "󰅀", x + w - 5.0, r1y, 10.0, false,
                                 rt_hot ? t->fg : t->muted);
                }

                if (has_mp) {
                    y = draw_now_playing_atom(card, cr, &s->players[a->mp_idx], a->mp_idx, s, x, r1y + 32.0, w, now_ms);
                } else {
                    y = r1y + 24.0;
                }
            }
        }

        if (s->nrecs > 0) {
            draw_full_hairline(card, cr, y);
            y += 19.0;
            wl_draw_text(card, cr, "Recording", x, y + 6.0, 12.0, true, t->accent, WL_ALIGN_LEFT);
            y += 22.0;
            for (int i = 0; i < s->nrecs; i++) {
                RecStream *r = &s->recs[i];
                double cy = y + REC_H * 0.5;
                r->mu_x = x + w - 24.0; r->mu_y = cy - 12.0; r->mu_w = 24.0; r->mu_h = 24.0;
                wl_draw_row_bg(card, cr, x, y, w, REC_H, s->hov_rec_mu == i);
                wl_draw_dot(cr, x + 11.0, cy, 2.7, r->muted ? t->muted : t->accent);
                wl_draw_text_ellipsis(card, cr, r->name, x + 24.0, cy, w - 56.0, 12.0, false, r->muted ? t->muted : t->fg_bright);
                wl_draw_icon(card, cr, r->muted ? "󰍭" : "󰍬", r->mu_x + 12.0, cy, 12.5, false,
                             (s->hov_rec_mu == i) ? t->accent : (r->muted ? t->warn : t->fg));
                y += REC_H;
            }
            y += 14.0;
        }
    }

    cairo_restore(cr);
    wl_draw_scrollbar(card, cr, card->card_w - 6.0, s->body_y + 4.0, s->body_h - 4.0, s->scroll_y, s->max_scroll);

    /* Floating dropdown overlay drawn ABOVE clipped body (zero layout shift!) */
    draw_dropdown(card, cr, s);
}

static void media_seek_to(AudioState *s, MediaPlayer *mp, int64_t target_ms, bool send_dbus) {
    if (target_ms < 0) target_ms = 0;
    if (mp->dur_ms > 0 && target_ms > mp->dur_ms) target_ms = mp->dur_ms;
    double now = wl_now_ms();
    int64_t cur_ms = media_current_pos_ms(mp, now, true);
    mp->pos_ms = target_ms;
    mp->pos_ref_ms = now;
    if (!send_dbus || !s->bus || !mp->can_seek) return;

    if (mp->track_id[0]) {
        (void)sd_bus_call_method_async(s->bus, NULL, mp->bus_name,
                                       "/org/mpris/MediaPlayer2",
                                       "org.mpris.MediaPlayer2.Player",
                                       "SetPosition", NULL, NULL, "ox",
                                       mp->track_id, (int64_t)(target_ms * 1000LL));
    } else {
        int64_t delta_us = (target_ms - cur_ms) * 1000LL;
        (void)sd_bus_call_method_async(s->bus, NULL, mp->bus_name,
                                       "/org/mpris/MediaPlayer2",
                                       "org.mpris.MediaPlayer2.Player",
                                       "Seek", NULL, NULL, "x", delta_us);
    }
    sd_bus_flush(s->bus);
}

static void apply_drag(WlCard *card, AudioState *s, double cx, bool force) {
    double now = wl_now_ms();
    if (s->drag_target >= 200 && s->drag_target < 200 + s->nplayers) {
        MediaPlayer *mp = &s->players[s->drag_target - 200];
        if (mp->dur_ms > 0 && mp->seek_w > 1.0) {
            double f = (cx - mp->seek_x) / mp->seek_w;
            if (f < 0.0) f = 0.0;
            if (f > 1.0) f = 1.0;
            int64_t target_ms = (int64_t)llround(f * (double)mp->dur_ms);
            /* Preview visually during press/drag; commit ONE clean SetPosition on release (zero audio stutter!) */
            media_seek_to(s, mp, target_ms, force);
            if (force) s->last_cmd_ms = now;
        }
        return;
    }
    s->last_user_vol_ms = now;
    bool send = force || (now - s->last_cmd_ms >= 55.0);
    if (s->drag_target == 1) {
        double f = wl_slider_frac_from_x(cx, s->sink_sl_x, s->sink_sl_w);
        bool unmute = s->sink_muted && f > 0.005;
        s->sink_vol = f;
        if (unmute) s->sink_muted = false;
        sync_default_sink_vol_cache(s, f, s->sink_muted);
        if (send || unmute) {
            s->sink_vol_dirty = false;
            set_wpctl_vol("@DEFAULT_AUDIO_SINK@", f, unmute);
            s->last_cmd_ms = wl_now_ms();
            s->last_user_vol_ms = s->last_cmd_ms;
        } else {
            s->sink_vol_dirty = true;
            card->tick_ms = 55;
        }
    } else if (s->drag_target == 2) {
        double f = wl_slider_frac_from_x(cx, s->src_sl_x, s->src_sl_w);
        bool unmute = s->src_muted && f > 0.005;
        s->src_vol = f;
        if (unmute) s->src_muted = false;
        sync_default_src_vol_cache(s, f, s->src_muted);
        if (send || unmute) {
            s->src_vol_dirty = false;
            set_wpctl_vol("@DEFAULT_AUDIO_SOURCE@", f, unmute);
            s->last_cmd_ms = wl_now_ms();
            s->last_user_vol_ms = s->last_cmd_ms;
        } else {
            s->src_vol_dirty = true;
            card->tick_ms = 55;
        }
    } else if (s->drag_target >= 100 && s->drag_target < 100 + s->napps) {
        int ai = s->drag_target - 100;
        AppStream *a = &s->apps[ai];
        double f = wl_slider_frac_from_x(cx, a->sl_x, a->sl_w);
        bool unmute = a->muted && f > 0.005;
        a->vol = f;
        if (unmute) a->muted = false;
        if (send || unmute) {
            s->app_vol_dirty = -1;
            set_app_vol(a, f, unmute);
            s->last_cmd_ms = wl_now_ms();
            s->last_user_vol_ms = s->last_cmd_ms;
        } else {
            s->app_vol_dirty = ai;
            card->tick_ms = 55;
        }
    }
}

static bool hit(double cx, double cy, double x, double y, double w, double h) {
    return cx >= x && cx <= x + w && cy >= y && cy <= y + h;
}

static bool cb_motion(WlCard *card, double cx, double cy, void *ud) {
    AudioState *s = (AudioState *)ud;
    if (s->drag_target != 0) {
        apply_drag(card, s, cx, false);
        wl_card_redraw(card);
        return true;
    }

    if (s->dd_kind != DD_NONE) {
        int oh = s->dd_hov;
        s->dd_hov = -1;
        if (hit(cx, cy, s->dd_x, s->dd_y + 4.0, s->dd_w, s->dd_nitems * DD_ROW_H)) {
            int idx = (int)((cy - (s->dd_y + 4.0)) / DD_ROW_H);
            if (idx >= 0 && idx < s->dd_nitems) s->dd_hov = idx;
        }
        if (oh != s->dd_hov) wl_card_redraw(card);
        return s->dd_hov >= 0;
    }

    int o_tb = s->hov_tab;
    int o_sk = s->hov_sink, o_skm = s->hov_sink_mu_i;
    int o_sr = s->hov_src, o_srm = s->hov_src_mu_i;
    int o_asl = s->hov_app_sl, o_amu = s->hov_app_mu, o_art = s->hov_app_rt;
    int o_rmu = s->hov_rec_mu, o_cd = s->hov_card, o_mb = s->hov_media_btn, o_mi = s->hov_media_idx;
    int o_ms = s->hov_seek_idx;
    bool o1 = s->hov_sink_sl, o2 = s->hov_sink_mu, o3 = s->hov_src_sl, o4 = s->hov_src_mu;
    bool o5 = s->hov_eq, o6 = s->hov_mode;

    s->hov_tab = -1;
    s->hov_sink = -1; s->hov_sink_mu_i = -1;
    s->hov_src = -1; s->hov_src_mu_i = -1;
    s->hov_app_sl = -1; s->hov_app_mu = -1; s->hov_app_rt = -1;
    s->hov_rec_mu = -1; s->hov_card = -1; s->hov_media_btn = 0; s->hov_media_idx = -1;
    s->hov_seek_idx = -1;
    s->hov_sink_sl = s->hov_sink_mu = s->hov_src_sl = s->hov_src_mu = false;

    s->hov_eq   = hit(cx, cy, s->eq_x, s->eq_y, BTN_SZ, BTN_SZ);
    s->hov_mode = hit(cx, cy, s->mode_x, s->mode_y, BTN_SZ, BTN_SZ);
    if (s->full) {
        if (hit(cx, cy, s->tab_dev_x, s->tab_dev_y, s->tab_dev_w, s->tab_dev_h)) s->hov_tab = 0;
        else if (hit(cx, cy, s->tab_app_x, s->tab_app_y, s->tab_app_w, s->tab_app_h)) s->hov_tab = 1;
    }

    if (cy >= s->body_y && cy <= s->body_y + s->body_h) {
        double px = card_pad_x(s);
        double mu_x0 = card->card_w - px - 24.0;

        if (!s->full || s->tab == 0) {
            s->hov_sink_sl = hit(cx, cy, s->sink_sl_x - 4, s->sink_sl_y, s->sink_sl_w + 8, s->sink_sl_h);
            s->hov_sink_mu = hit(cx, cy, s->sink_mu_x, s->sink_mu_y, s->sink_mu_w, s->sink_mu_h);
            if (cx >= px && cx <= card->card_w - px) {
                for (int i = 0; i < s->nsinks; i++) {
                    if (cy >= s->sink_row_y[i] && cy <= s->sink_row_y[i] + ROW_H) {
                        s->hov_sink = i;
                        if (cx >= mu_x0) s->hov_sink_mu_i = i;
                        break;
                    }
                }
            }
        }

        if (!s->full || s->tab == 1) {
            for (int i = 0; i < s->nplayers; i++) {
                MediaPlayer *mp = &s->players[i];
                if (mp->row_y > -1e5 && cy >= mp->row_y && cy <= mp->row_y + 26.0) {
                    double my0 = mp->row_y + 1.0;
                    if ((mp->can_prev || mp->can_seek) && hit(cx, cy, mp->prev_x, my0, BTN_SZ, BTN_SZ)) {
                        s->hov_media_idx = i; s->hov_media_btn = 1;
                    } else if (hit(cx, cy, mp->play_x, my0, BTN_SZ, BTN_SZ)) {
                        s->hov_media_idx = i; s->hov_media_btn = 2;
                    } else if (mp->can_next && hit(cx, cy, mp->next_x, my0, BTN_SZ, BTN_SZ)) {
                        s->hov_media_idx = i; s->hov_media_btn = 3;
                    }
                }
                if (mp->dur_ms > 0 && mp->can_seek && mp->seek_w > 1.0 &&
                    hit(cx, cy, mp->seek_x - 4.0, mp->seek_y, mp->seek_w + 8.0, mp->seek_h)) {
                    s->hov_seek_idx = i;
                }
            }
        }

        if (s->full && s->tab == 0) {
            s->hov_src_sl = hit(cx, cy, s->src_sl_x - 4, s->src_sl_y, s->src_sl_w + 8, s->src_sl_h);
            s->hov_src_mu = hit(cx, cy, s->src_mu_x, s->src_mu_y, s->src_mu_w, s->src_mu_h);
            if (cx >= px && cx <= card->card_w - px) {
                for (int i = 0; i < s->nsources; i++) {
                    if (cy >= s->src_row_y[i] && cy <= s->src_row_y[i] + ROW_H) {
                        s->hov_src = i;
                        if (cx >= mu_x0) s->hov_src_mu_i = i;
                        break;
                    }
                }
                for (int i = 0; i < s->ncards; i++) {
                    if (cy >= s->cards[i].row_y && cy <= s->cards[i].row_y + PROF_H) { s->hov_card = i; break; }
                }
            }
        } else if (s->full && s->tab == 1) {
            for (int i = 0; i < s->napps; i++) {
                AppStream *a = &s->apps[i];
                if (hit(cx, cy, a->sl_x - 4, a->sl_y, a->sl_w + 8, a->sl_h)) s->hov_app_sl = i;
                if (hit(cx, cy, a->mu_x, a->mu_y, a->mu_w, a->mu_h)) s->hov_app_mu = i;
                if (hit(cx, cy, a->rt_x, a->rt_y, a->rt_w, a->rt_h)) s->hov_app_rt = i;
            }
            for (int i = 0; i < s->nrecs; i++) {
                if (cx >= px && cx <= card->card_w - px &&
                    cy >= s->recs[i].mu_y - 3 && cy <= s->recs[i].mu_y + REC_H) s->hov_rec_mu = i;
            }
        }
    }

    if (s->hov_sink >= 0 || s->hov_src >= 0) s->kb_idx = -1;

    if (o_tb != s->hov_tab || o_sk != s->hov_sink || o_skm != s->hov_sink_mu_i ||
        o_sr != s->hov_src || o_srm != s->hov_src_mu_i ||
        o_asl != s->hov_app_sl || o_amu != s->hov_app_mu || o_art != s->hov_app_rt ||
        o_rmu != s->hov_rec_mu || o_cd != s->hov_card || o_mb != s->hov_media_btn || o_mi != s->hov_media_idx ||
        o_ms != s->hov_seek_idx ||
        o1 != s->hov_sink_sl || o2 != s->hov_sink_mu || o3 != s->hov_src_sl || o4 != s->hov_src_mu ||
        o5 != s->hov_eq || o6 != s->hov_mode) {
        wl_card_redraw(card);
    }

    return s->hov_tab >= 0 || s->hov_sink >= 0 || s->hov_src >= 0 || s->hov_app_sl >= 0 || s->hov_app_mu >= 0 ||
           s->hov_app_rt >= 0 || s->hov_rec_mu >= 0 || s->hov_card >= 0 || s->hov_media_btn > 0 ||
           s->hov_seek_idx >= 0 ||
           s->hov_sink_sl || s->hov_sink_mu || s->hov_src_sl || s->hov_src_mu || s->hov_eq || s->hov_mode;
}

static void open_eq(WlCard *card) {
    const char *home = getenv("HOME");
    char bin[PATH_MAX];
    snprintf(bin, sizeof(bin), "%s/.local/bin/eqpick", home ? home : ".");
    char *argv[] = { bin, NULL };
    launch_detached(argv);
    wl_card_quit(card);
}

static void switch_tab(WlCard *card, AudioState *s, int tab) {
    if (s->tab == tab) return;
    close_dropdown(s);
    s->tab = tab;
    s->scroll_y = 0.0;
    s->kb_idx = -1;
    sync_size(card, s);
}

static void toggle_full(WlCard *card, AudioState *s) {
    close_dropdown(s);
    s->full = !s->full;
    s->scroll_y = 0.0;
    s->kb_idx = -1;
    refresh_audio_nodes(s);
    refresh_mpris(s);
    refresh_streams_and_cards(s);
    sync_size(card, s);
}

/* Switch CURRENT active sink via WirePlumber session.override hook (never reverts on volume press!) */
static void activate_sink_current(WlCard *card, AudioState *s, int idx) {
    if (idx < 0 || idx >= s->nsinks) return;
    char *argv[] = { "pw-metadata", "-n", "default", "0", "session.override.audio.sink", s->sinks[idx].pw_name, "Spa:String", NULL };
    run_wait(argv);
    s->last_user_vol_ms = wl_now_ms();
    for (int i = 0; i < s->nsinks; i++) s->sinks[i].is_default = (i == idx);
    s->sink_vol = s->sinks[idx].vol;
    s->sink_muted = s->sinks[idx].muted;
    for (int i = 0; i < s->napps; i++) {
        if (!s->apps[i].pinned) s->apps[i].sink_idx = s->sinks[idx].idx;
    }
    wl_card_redraw(card);
}

/* Set PERSISTENT default sink (clears session.override + sets default.configured.audio.sink) */
static void set_sink_default(WlCard *card, AudioState *s, int idx) {
    if (idx < 0 || idx >= s->nsinks) return;
    char *clr[] = { "pw-metadata", "-n", "default", "-d", "0", "session.override.audio.sink", NULL };
    run_wait(clr);
    char *argv[] = { "pactl", "set-default-sink", s->sinks[idx].pw_name, NULL };
    run_wait(argv);
    s->last_user_vol_ms = wl_now_ms();
    for (int i = 0; i < s->nsinks; i++) {
        s->sinks[i].is_cfg_default = (i == idx);
        s->sinks[i].is_default = (i == idx);
    }
    s->sink_vol = s->sinks[idx].vol;
    s->sink_muted = s->sinks[idx].muted;
    for (int i = 0; i < s->napps; i++) {
        if (!s->apps[i].pinned) s->apps[i].sink_idx = s->sinks[idx].idx;
    }
    wl_card_redraw(card);
}

/* Switch CURRENT active source via WirePlumber session.override hook */
static void activate_source_current(WlCard *card, AudioState *s, int idx) {
    if (idx < 0 || idx >= s->nsources) return;
    char *argv[] = { "pw-metadata", "-n", "default", "0", "session.override.audio.source", s->sources[idx].pw_name, "Spa:String", NULL };
    run_wait(argv);
    s->last_user_vol_ms = wl_now_ms();
    for (int i = 0; i < s->nsources; i++) s->sources[i].is_default = (i == idx);
    s->src_vol = s->sources[idx].vol;
    s->src_muted = s->sources[idx].muted;
    wl_card_redraw(card);
}

/* Set PERSISTENT default source (clears session.override + sets default.configured.audio.source) */
static void set_source_default(WlCard *card, AudioState *s, int idx) {
    if (idx < 0 || idx >= s->nsources) return;
    char *clr[] = { "pw-metadata", "-n", "default", "-d", "0", "session.override.audio.source", NULL };
    run_wait(clr);
    char *argv[] = { "pactl", "set-default-source", s->sources[idx].pw_name, NULL };
    run_wait(argv);
    s->last_user_vol_ms = wl_now_ms();
    for (int i = 0; i < s->nsources; i++) {
        s->sources[i].is_cfg_default = (i == idx);
        s->sources[i].is_default = (i == idx);
    }
    s->src_vol = s->sources[idx].vol;
    s->src_muted = s->sources[idx].muted;
    wl_card_redraw(card);
}

static void media_send_method(AudioState *s, const MediaPlayer *mp, const char *method) {
    if (!s->bus || !mp->bus_name[0]) return;
    (void)sd_bus_call_method_async(s->bus, NULL, mp->bus_name,
                                   "/org/mpris/MediaPlayer2",
                                   "org.mpris.MediaPlayer2.Player",
                                   method, NULL, NULL, "");
    sd_bus_flush(s->bus);
}

static void select_dropdown_item(WlCard *card, AudioState *s, int idx) {
    if (s->dd_kind == DD_APP_SINK && s->dd_target >= 0 && s->dd_target < s->napps) {
        AppStream *a = &s->apps[s->dd_target];
        if (idx == 0) {
            /* Default: synchronously clear route rule + target.object + target.node on ALL app streams */
            a->pinned = false;
            char key[96];
            snprintf(key, sizeof(key), "app.route.%s", a->app_key);
            char *clr_r[] = { "pw-metadata", "-n", "default", "-d", "0", key, NULL };
            run_wait(clr_r);
            for (int k = 0; k < a->nstreams; k++) {
                if (a->node_ids[k] >= 0) {
                    char nid[16];
                    snprintf(nid, sizeof(nid), "%d", a->node_ids[k]);
                    char *c1[] = { "pw-metadata", "-n", "default", "-d", nid, "target.object", NULL };
                    char *c2[] = { "pw-metadata", "-n", "default", "-d", nid, "target.node", NULL };
                    run_wait(c1);
                    run_wait(c2);
                }
            }
            a->sink_idx = default_sink_idx(s);
        } else if (idx - 1 >= 0 && idx - 1 < s->nsinks) {
            /* Pin to specific sink via pw-metadata ONLY (zero pactl move-sink-input race) */
            AudioNode *snk = &s->sinks[idx - 1];
            a->pinned = true;
            a->sink_idx = snk->idx;
            char key[96];
            snprintf(key, sizeof(key), "app.route.%s", a->app_key);
            char *sav_r[] = { "pw-metadata", "-n", "default", "0", key, snk->pw_name, "Spa:String", NULL };
            run_wait(sav_r);
            for (int k = 0; k < a->nstreams; k++) {
                if (a->node_ids[k] >= 0) {
                    char nid[16];
                    snprintf(nid, sizeof(nid), "%d", a->node_ids[k]);
                    char *c_tn[] = { "pw-metadata", "-n", "default", "-d", nid, "target.node", NULL };
                    char *set_to[] = { "pw-metadata", "-n", "default", nid, "target.object", snk->pw_name, "Spa:String", NULL };
                    run_wait(c_tn);
                    run_wait(set_to);
                }
            }
        }
        close_dropdown(s);
        s->media_refresh_at_ms = wl_now_ms() + 300.0;
        wl_card_redraw(card);
        return;
    }

    if (s->dd_kind == DD_CARD_PROF && s->dd_target >= 0 && s->dd_target < s->ncards) {
        AudioCard *c = &s->cards[s->dd_target];
        if (idx >= 0 && idx < c->nprofs) {
            pid_t p = fork();
            if (p == 0) {
                int dn = open("/dev/null", O_RDWR);
                if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
                char *av[] = { "pactl", "set-card-profile", c->name, c->prof_names[idx], NULL };
                execvp("pactl", av); _exit(127);
            } else if (p > 0) waitpid(p, NULL, 0);
            close_dropdown(s);
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 120000000L };
            nanosleep(&ts, NULL);
            refresh_audio_nodes(s);
            refresh_mpris(s);
            refresh_streams_and_cards(s);
            sync_size(card, s);
            return;
        }
    }
    close_dropdown(s);
    wl_card_redraw(card);
}

static void cb_click(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    AudioState *s = (AudioState *)ud;
    if (btn != BTN_LEFT && btn != BTN_RIGHT) return;

    if (s->dd_kind != DD_NONE) {
        if (btn == BTN_LEFT && s->dd_hov >= 0) {
            select_dropdown_item(card, s, s->dd_hov);
        } else {
            close_dropdown(s);
            wl_card_redraw(card);
        }
        return;
    }

    /* Honest Media controls: strict Previous (or 0:00 if standalone seekable), Play/Pause, Next (only if CanGoNext) */
    if (btn == BTN_LEFT && s->hov_seek_idx >= 0 && s->hov_seek_idx < s->nplayers) {
        s->drag_target = 200 + s->hov_seek_idx;
        apply_drag(card, s, cx, false); /* visual snap on press; single commit on cb_release */
        wl_card_redraw(card);
        return;
    }
    if (btn == BTN_LEFT && s->hov_media_btn > 0 && s->hov_media_idx >= 0 && s->hov_media_idx < s->nplayers) {
        MediaPlayer *mp = &s->players[s->hov_media_idx];
        double now = wl_now_ms();
        if (s->hov_media_btn == 1) {
            if (mp->can_prev) {
                media_send_method(s, mp, "Previous");
                s->media_refresh_at_ms = now + 300.0;
            } else if (mp->can_seek) {
                media_seek_to(s, mp, 0, true);
                s->media_refresh_at_ms = now + 250.0;
            }
        } else if (s->hov_media_btn == 2) {
            mp->pos_ms = media_current_pos_ms(mp, now, false);
            mp->pos_ref_ms = now;
            media_send_method(s, mp, "PlayPause");
            snprintf(mp->status, sizeof(mp->status), "%s", strcmp(mp->status, "Playing") == 0 ? "Paused" : "Playing");
            s->media_refresh_at_ms = now + 350.0;
        } else if (s->hov_media_btn == 3 && mp->can_next) {
            media_send_method(s, mp, "Next");
            s->media_refresh_at_ms = now + 300.0;
        }
        wl_card_redraw(card);
        return;
    }

    /* Right-click on a device row sets it as persistent default */
    if (btn == BTN_RIGHT) {
        if ((!s->full || s->tab == 0) && s->hov_sink >= 0) { set_sink_default(card, s, s->hov_sink); return; }
        if (s->full && s->tab == 0 && s->hov_src >= 0) { set_source_default(card, s, s->hov_src); return; }
        return;
    }

    if (s->hov_mode) { toggle_full(card, s); return; }
    if (s->hov_eq)   { open_eq(card); return; }
    if (s->full && s->hov_tab >= 0) { switch_tab(card, s, s->hov_tab); return; }

    if (!s->full || s->tab == 0) {
        if (s->hov_sink_mu) {
            char *argv[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle", NULL };
            run_wait(argv);
            s->sink_muted = !s->sink_muted;
            sync_default_sink_vol_cache(s, s->sink_vol, s->sink_muted);
            s->last_user_vol_ms = wl_now_ms();
            wl_card_redraw(card);
            return;
        }
        if (s->hov_sink_sl) { s->drag_target = 1; apply_drag(card, s, cx, true); wl_card_redraw(card); return; }

        if (s->hov_sink_mu_i >= 0 && s->hov_sink_mu_i < s->nsinks) {
            AudioNode *n = &s->sinks[s->hov_sink_mu_i];
            char *argv[] = { "pactl", "set-sink-mute", n->pw_name, "toggle", NULL };
            run_wait(argv);
            n->muted = !n->muted;
            if (n->is_default) s->sink_muted = n->muted;
            s->last_user_vol_ms = wl_now_ms();
            wl_card_redraw(card);
            return;
        }
        if (s->hov_sink >= 0) { activate_sink_current(card, s, s->hov_sink); return; }
    }

    if (s->full && s->tab == 0) {
        if (s->hov_src_mu) {
            char *argv[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SOURCE@", "toggle", NULL };
            run_wait(argv);
            s->src_muted = !s->src_muted;
            sync_default_src_vol_cache(s, s->src_vol, s->src_muted);
            s->last_user_vol_ms = wl_now_ms();
            wl_card_redraw(card);
            return;
        }
        if (s->hov_src_sl) { s->drag_target = 2; apply_drag(card, s, cx, true); wl_card_redraw(card); return; }
        if (s->hov_src_mu_i >= 0 && s->hov_src_mu_i < s->nsources) {
            AudioNode *n = &s->sources[s->hov_src_mu_i];
            char *argv[] = { "pactl", "set-source-mute", n->pw_name, "toggle", NULL };
            run_wait(argv);
            n->muted = !n->muted;
            if (n->is_default) s->src_muted = n->muted;
            s->last_user_vol_ms = wl_now_ms();
            wl_card_redraw(card);
            return;
        }
        if (s->hov_src >= 0) { activate_source_current(card, s, s->hov_src); return; }

        if (s->hov_card >= 0 && s->hov_card < s->ncards) {
            AudioCard *c = &s->cards[s->hov_card];
            if (c->nprofs > 1) {
                open_dropdown(card, s, DD_CARD_PROF, s->hov_card,
                              c->chip_x, c->chip_y, c->chip_h, c->chip_w + 24.0, c->nprofs);
                wl_card_redraw(card);
            }
            return;
        }
    }

    if (s->full && s->tab == 1) {
        if (s->hov_app_rt >= 0 && s->hov_app_rt < s->napps && s->nsinks > 0) {
            AppStream *a = &s->apps[s->hov_app_rt];
            open_dropdown(card, s, DD_APP_SINK, s->hov_app_rt,
                          a->rt_x, a->rt_y, a->rt_h, a->rt_w + 18.0, s->nsinks + 1);
            wl_card_redraw(card);
            return;
        }
        if (s->hov_app_mu >= 0 && s->hov_app_mu < s->napps) {
            AppStream *a = &s->apps[s->hov_app_mu];
            a->muted = !a->muted;
            save_app_meta("mute", a->app_key, a->muted ? "true" : "false");
            for (int k = 0; k < a->nstreams; k++) {
                if (a->ids[k] >= 0) {
                    char idb[16]; snprintf(idb, sizeof(idb), "%d", a->ids[k]);
                    char *argv[] = { "pactl", "set-sink-input-mute", idb, a->muted ? "1" : "0", NULL };
                    run_bg(argv);
                }
            }
            wl_card_redraw(card);
            return;
        }
        if (s->hov_app_sl >= 0 && s->hov_app_sl < s->napps) {
            s->drag_target = 100 + s->hov_app_sl;
            apply_drag(card, s, cx, true);
            wl_card_redraw(card);
            return;
        }
        if (s->hov_rec_mu >= 0 && s->hov_rec_mu < s->nrecs) {
            RecStream *r = &s->recs[s->hov_rec_mu];
            char idb[16]; snprintf(idb, sizeof(idb), "%d", r->id);
            char *argv[] = { "pactl", "set-source-output-mute", idb, "toggle", NULL };
            run_bg(argv);
            r->muted = !r->muted;
            wl_card_redraw(card);
            return;
        }
    }
    (void)cy;
}

static void cb_release(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    (void)cy; (void)btn;
    AudioState *s = (AudioState *)ud;
    if (s->drag_target != 0) {
        bool was_seek = (s->drag_target >= 200);
        apply_drag(card, s, cx, true);
        s->drag_target = 0;
        if (was_seek) s->media_refresh_at_ms = wl_now_ms() + 250.0;
        card->tick_ms = 500;
        wl_card_redraw(card);
    }
}

static void cb_scroll(WlCard *card, double cx, double cy, double dy, void *ud) {
    (void)cx; (void)cy;
    AudioState *s = (AudioState *)ud;
    if (s->dd_kind != DD_NONE) return;
    double delta = (dy < 0) ? 0.05 : -0.05;
    double now = wl_now_ms();
    if ((!s->full || s->tab == 0) && s->hov_sink_sl) {
        bool unmute = s->sink_muted;
        s->sink_vol = fmax(0.0, fmin(1.5, s->sink_vol + delta)); s->sink_muted = false;
        sync_default_sink_vol_cache(s, s->sink_vol, false);
        s->last_user_vol_ms = now;
        if (unmute || now - s->last_cmd_ms >= 55.0) { s->sink_vol_dirty = false; set_wpctl_vol("@DEFAULT_AUDIO_SINK@", s->sink_vol, unmute); s->last_cmd_ms = wl_now_ms(); s->last_user_vol_ms = s->last_cmd_ms; }
        else { s->sink_vol_dirty = true; card->tick_ms = 55; }
    } else if (s->full && s->tab == 0 && s->hov_src_sl) {
        bool unmute = s->src_muted;
        s->src_vol = fmax(0.0, fmin(1.5, s->src_vol + delta)); s->src_muted = false;
        sync_default_src_vol_cache(s, s->src_vol, false);
        s->last_user_vol_ms = now;
        if (unmute || now - s->last_cmd_ms >= 55.0) { s->src_vol_dirty = false; set_wpctl_vol("@DEFAULT_AUDIO_SOURCE@", s->src_vol, unmute); s->last_cmd_ms = wl_now_ms(); s->last_user_vol_ms = s->last_cmd_ms; }
        else { s->src_vol_dirty = true; card->tick_ms = 55; }
    } else if (s->full && s->tab == 1 && s->hov_app_sl >= 0 && s->hov_app_sl < s->napps) {
        AppStream *a = &s->apps[s->hov_app_sl];
        bool unmute = a->muted;
        a->vol = fmax(0.0, fmin(1.5, a->vol + delta)); a->muted = false;
        s->last_user_vol_ms = now;
        if (unmute || now - s->last_cmd_ms >= 55.0) { s->app_vol_dirty = -1; set_app_vol(a, a->vol, unmute); s->last_cmd_ms = wl_now_ms(); s->last_user_vol_ms = s->last_cmd_ms; }
        else { s->app_vol_dirty = s->hov_app_sl; card->tick_ms = 55; }
    } else if (s->max_scroll > 0.5) {
        s->scroll_y = fmax(0.0, fmin(s->max_scroll, s->scroll_y + dy * 2.5));
    } else {
        bool unmute = s->sink_muted;
        s->sink_vol = fmax(0.0, fmin(1.5, s->sink_vol + delta)); s->sink_muted = false;
        sync_default_sink_vol_cache(s, s->sink_vol, false);
        s->last_user_vol_ms = now;
        if (unmute || now - s->last_cmd_ms >= 55.0) { s->sink_vol_dirty = false; set_wpctl_vol("@DEFAULT_AUDIO_SINK@", s->sink_vol, unmute); s->last_cmd_ms = wl_now_ms(); s->last_user_vol_ms = s->last_cmd_ms; }
        else { s->sink_vol_dirty = true; card->tick_ms = 55; }
    }
    wl_card_redraw(card);
}

static void cb_key(WlCard *card, xkb_keysym_t sym, const char *utf8, bool ctrl, bool shift, void *ud) {
    (void)utf8; (void)ctrl; (void)shift;
    AudioState *s = (AudioState *)ud;
    if (s->dd_kind != DD_NONE) {
        if (sym == XKB_KEY_Escape) { close_dropdown(s); wl_card_redraw(card); }
        return;
    }
    int tot = total_kb_rows(s);
    switch (sym) {
        case XKB_KEY_Escape:
        case XKB_KEY_q: wl_card_quit(card); return;
        case XKB_KEY_Tab:
            if (s->full) switch_tab(card, s, s->tab == 0 ? 1 : 0);
            else toggle_full(card, s);
            return;
        case XKB_KEY_1: if (s->full) switch_tab(card, s, 0); return;
        case XKB_KEY_2: if (s->full) switch_tab(card, s, 1); return;
        case XKB_KEY_e: open_eq(card); return;
        case XKB_KEY_m: {
            char *av[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle", NULL };
            run_wait(av); s->sink_muted = !s->sink_muted;
            sync_default_sink_vol_cache(s, s->sink_vol, s->sink_muted);
            s->last_user_vol_ms = wl_now_ms();
            wl_card_redraw(card); return;
        }
        case XKB_KEY_Down: case XKB_KEY_j:
            if (tot > 0) { s->kb_idx = (s->kb_idx + 1) % tot; s->hov_sink = -1; s->hov_src = -1; wl_card_redraw(card); }
            return;
        case XKB_KEY_Up: case XKB_KEY_k:
            if (tot > 0) { s->kb_idx = (s->kb_idx <= 0) ? (tot - 1) : (s->kb_idx - 1); s->hov_sink = -1; s->hov_src = -1; wl_card_redraw(card); }
            return;
        case XKB_KEY_Return: case XKB_KEY_KP_Enter: case XKB_KEY_space:
            if (s->kb_idx >= 0 && s->kb_idx < s->nsinks) activate_sink_current(card, s, s->kb_idx);
            else if (s->full && s->tab == 0 && s->kb_idx >= s->nsinks && s->kb_idx < tot) activate_source_current(card, s, s->kb_idx - s->nsinks);
            return;
        case XKB_KEY_Left: case XKB_KEY_minus: {
            double now = wl_now_ms();
            bool unmute = s->sink_muted;
            s->sink_vol = fmax(0.0, s->sink_vol - 0.05); s->sink_muted = false;
            sync_default_sink_vol_cache(s, s->sink_vol, false);
            s->last_user_vol_ms = now;
            if (unmute || now - s->last_cmd_ms >= 55.0) { s->sink_vol_dirty = false; set_wpctl_vol("@DEFAULT_AUDIO_SINK@", s->sink_vol, unmute); s->last_cmd_ms = wl_now_ms(); s->last_user_vol_ms = s->last_cmd_ms; }
            else { s->sink_vol_dirty = true; card->tick_ms = 55; }
            wl_card_redraw(card); return;
        }
        case XKB_KEY_Right: case XKB_KEY_plus: case XKB_KEY_equal: {
            double now = wl_now_ms();
            bool unmute = s->sink_muted;
            s->sink_vol = fmin(1.5, s->sink_vol + 0.05); s->sink_muted = false;
            sync_default_sink_vol_cache(s, s->sink_vol, false);
            s->last_user_vol_ms = now;
            if (unmute || now - s->last_cmd_ms >= 55.0) { s->sink_vol_dirty = false; set_wpctl_vol("@DEFAULT_AUDIO_SINK@", s->sink_vol, unmute); s->last_cmd_ms = wl_now_ms(); s->last_user_vol_ms = s->last_cmd_ms; }
            else { s->sink_vol_dirty = true; card->tick_ms = 55; }
            wl_card_redraw(card); return;
        }
        default: break;
    }
}

int main(int argc, char **argv) {
    double t0 = wl_now_ms();
    bool full = false, bench = false;
    int start_tab = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--full") == 0) full = true;
        else if (strcmp(argv[i], "--apps") == 0) { full = true; start_tab = 1; }
        else if (strcmp(argv[i], "--bench") == 0) bench = true;
    }

    AudioState s;
    memset(&s, 0, sizeof(s));
    s.full = full;
    s.tab = start_tab;
    s.kb_idx = -1;
    s.hov_tab = -1;
    s.dd_target = -1; s.dd_hov = -1;
    s.hov_sink = -1; s.hov_sink_mu_i = -1;
    s.hov_src = -1; s.hov_src_mu_i = -1;
    s.hov_app_sl = -1; s.hov_app_mu = -1; s.hov_app_rt = -1;
    s.hov_rec_mu = -1; s.hov_card = -1; s.hov_media_idx = -1; s.hov_seek_idx = -1;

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
        .on_tick        = cb_tick,
    };
    int rc = wl_card_run(&card);
    if (s.bus) sd_bus_flush_close_unref(s.bus);
    return rc;
}
