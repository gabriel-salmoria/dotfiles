#define _GNU_SOURCE
#include "media.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <time.h>
#include <unistd.h>

#define MAX_SINKS       16
#define MAX_APPS        20
#define MAX_APP_STREAMS 8
#define MAX_PLAYERS     10

typedef struct {
    int idx;
    char pw_name[128];
    char name[96];
    double vol;
    bool muted;
    bool is_default;
    bool is_bt;
} MediaSink;

typedef struct {
    int virtual_sink_idx;
    char slug[96];
    int hw_sink_idx;
} EqFilterMap;

typedef struct {
    char bus_name[128];
    char track_id[192];
    char app[48];
    char app_key[48];
    bool is_playing;
    bool can_prev;
    bool can_next;
    bool can_seek;
    uint32_t pos_ms;
    uint32_t dur_ms;
    char title[128];
    char artist[96];
} MprisPlayer;

typedef struct {
    int ids[MAX_APP_STREAMS];
    int node_ids[MAX_APP_STREAMS];
    int raw_sinks[MAX_APP_STREAMS];
    int nstreams;
    int sink_idx;
    bool pinned;
    char name[96];
    char app_key[48];
    double vol;
    bool muted;
    int mp_idx;
} MediaApp;

typedef struct {
    char app_key[48];
    char route_pw[128];
    bool has_vol;
    double vol;
    bool has_mute;
    bool muted;
} AppRule;

struct MediaMgr {
    MediaSendCb send_cb;
    void *ud;
    bool watching;

    sd_bus *bus;
    sd_bus_slot *slot_props;
    sd_bus_slot *slot_seeked;
    sd_bus_slot *slot_names;
    bool bus_dirty;
    bool seek_dirty;
    double last_refresh_ms;
    double next_refresh_ms;

    double master_vol;
    bool master_muted;
    char meta_cur_sink[128];

    double src_vol;
    bool src_muted;
    char meta_cur_src[128];

    MediaSink sinks[MAX_SINKS];
    int nsinks;
    MediaSink sources[MAX_SINKS];
    int nsources;
    EqFilterMap fmaps[MAX_SINKS];
    int nfmaps;
    MprisPlayer players[MAX_PLAYERS];
    int nplayers;
    MediaApp apps[MAX_APPS];
    int napps;
    AppRule rules[MAX_APPS];
    int nrules;

    uint8_t last_hash[32];
    bool has_last_hash;
    uint32_t last_sent_pos_ms[MAX_APPS];
    bool last_sent_playing[MAX_APPS];
    int last_sent_napps;
    double last_push_ms;
};

static double media_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static void run_cmd_wait(char *const argv[]) {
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

static void run_cmd_bg(char *const argv[]) {
    pid_t p = fork();
    if (p == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        pid_t p2 = fork();
        if (p2 == 0) { execvp(argv[0], argv); _exit(127); }
        _exit(0);
    } else if (p > 0) {
        waitpid(p, NULL, 0);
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
    p = strchr(p + 6, ':'); if (!p) return;
    p = strchr(p + 1, '"'); if (!p) return;
    p++;
    const char *e = strchr(p, '"');
    if (!e || e <= p) return;
    size_t len = (size_t)(e - p);
    if (len >= sz) len = sz - 1;
    memcpy(out, p, len);
    out[len] = '\0';
}

static AppRule *find_or_add_rule(MediaMgr *m, const char *key) {
    for (int i = 0; i < m->nrules; i++) {
        if (strcmp(m->rules[i].app_key, key) == 0) return &m->rules[i];
    }
    if (m->nrules >= MAX_APPS) return NULL;
    AppRule *r = &m->rules[m->nrules++];
    memset(r, 0, sizeof(*r));
    snprintf(r->app_key, sizeof(r->app_key), "%.47s", key);
    return r;
}

static void save_app_meta(const char *kind, const char *app_key, const char *val) {
    if (!app_key || !app_key[0]) return;
    char key[96];
    snprintf(key, sizeof(key), "app.%s.%s", kind, app_key);
    char *av[] = { "pw-metadata", "-n", "default", "0", key, (char *)val, "Spa:String", NULL };
    run_cmd_bg(av);
}

/* ---------- Native Zero-Fork sd-bus MPRIS Discovery & Control ---------- */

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

static bool query_mpris_player(sd_bus *bus, const char *bus_name, MprisPlayer *mp) {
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
    mp->is_playing = (status && strcmp(status, "Playing") == 0);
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
        uint64_t ms = (uint64_t)pos_us / 1000ULL;
        mp->pos_ms = ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
    }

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
                                uint64_t ms = 0;
                                if (contents[0] == 'x') {
                                    int64_t us = 0;
                                    if (sd_bus_message_read_basic(reply, 'x', &us) > 0 && us > 0) ms = (uint64_t)us / 1000ULL;
                                } else {
                                    uint64_t us = 0;
                                    if (sd_bus_message_read_basic(reply, 't', &us) > 0 && us > 0) ms = us / 1000ULL;
                                }
                                mp->dur_ms = ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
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
    return mp->title[0] != '\0' || mp->is_playing;
}

static void refresh_mpris(MediaMgr *m) {
    m->nplayers = 0;
    if (!m->bus) return;
    char **names = NULL;
    if (sd_bus_list_names(m->bus, &names, NULL) < 0 || !names) return;
    for (char **p = names; *p && m->nplayers < MAX_PLAYERS; p++) {
        if (strncmp(*p, "org.mpris.MediaPlayer2.", 23) != 0) continue;
        if (strcmp(*p, "org.mpris.MediaPlayer2.playerctld") == 0) continue;
        MprisPlayer tmp;
        if (query_mpris_player(m->bus, *p, &tmp)) {
            m->players[m->nplayers++] = tmp;
        }
    }
    for (char **p = names; *p; p++) free(*p);
    free(names);
}

static int on_bus_signal(sd_bus_message *msg, void *ud, sd_bus_error *err) {
    (void)msg; (void)err;
    MediaMgr *m = (MediaMgr *)ud;
    m->bus_dirty = true;
    return 0;
}

static int on_seeked_signal(sd_bus_message *msg, void *ud, sd_bus_error *err) {
    (void)msg; (void)err;
    MediaMgr *m = (MediaMgr *)ud;
    m->bus_dirty = true;
    m->seek_dirty = true;
    return 0;
}

static int on_name_owner_changed(sd_bus_message *msg, void *ud, sd_bus_error *err) {
    (void)err;
    MediaMgr *m = (MediaMgr *)ud;
    const char *name = NULL;
    if (sd_bus_message_read_basic(msg, 's', &name) > 0 && name &&
        strncmp(name, "org.mpris.MediaPlayer2.", 23) == 0) {
        m->bus_dirty = true;
    }
    return 0;
}

/* ---------- PipeWire Snapshot (Exact Twin of audiopick.c) ---------- */

static int default_sink_pos(const MediaMgr *m) {
    for (int i = 0; i < m->nsinks; i++) if (m->sinks[i].is_default) return i;
    return m->nsinks > 0 ? 0 : -1;
}

static int sink_pos_by_id(const MediaMgr *m, int pw_idx) {
    for (int i = 0; i < m->nsinks; i++) {
        if (m->sinks[i].idx == pw_idx) return i;
    }
    for (int i = 0; i < m->nfmaps; i++) {
        if (m->fmaps[i].virtual_sink_idx == pw_idx && m->fmaps[i].hw_sink_idx >= 0) {
            for (int j = 0; j < m->nsinks; j++) {
                if (m->sinks[j].idx == m->fmaps[i].hw_sink_idx) return j;
            }
        }
    }
    return default_sink_pos(m);
}

static int sink_pos_by_pw_name(const MediaMgr *m, const char *pw_name) {
    for (int i = 0; i < m->nsinks; i++) {
        if (strcmp(m->sinks[i].pw_name, pw_name) == 0) return i;
    }
    return -1;
}

static void refresh_pw_metadata(MediaMgr *m) {
    m->nrules = 0;
    m->meta_cur_sink[0] = '\0';
    m->meta_cur_src[0] = '\0';
    FILE *fp = popen("pw-metadata -n default 2>/dev/null", "r");
    if (!fp) return;
    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        char *kp = strstr(line, "key:'"); if (!kp) continue;
        kp += 5;
        char *ke = strchr(kp, '\''); if (!ke) continue;
        *ke = '\0';
        char *vp = strstr(ke + 1, "value:'"); if (!vp) continue;
        vp += 7;
        char *ve = strchr(vp, '\''); if (!ve) continue;
        *ve = '\0';

        if (strcmp(kp, "default.audio.sink") == 0) {
            parse_json_name_val(vp, m->meta_cur_sink, sizeof(m->meta_cur_sink));
        } else if (strcmp(kp, "default.audio.source") == 0) {
            parse_json_name_val(vp, m->meta_cur_src, sizeof(m->meta_cur_src));
        } else if (strncmp(kp, "app.route.", 10) == 0 && kp[10]) {
            AppRule *r = find_or_add_rule(m, kp + 10);
            if (r) snprintf(r->route_pw, sizeof(r->route_pw), "%.127s", vp);
        } else if (strncmp(kp, "app.vol.", 8) == 0 && kp[8]) {
            AppRule *r = find_or_add_rule(m, kp + 8);
            if (r) { r->has_vol = true; r->vol = fmax(0.0, fmin(1.5, atof(vp))); }
        } else if (strncmp(kp, "app.mute.", 9) == 0 && kp[9]) {
            AppRule *r = find_or_add_rule(m, kp + 9);
            if (r) { r->has_mute = true; r->muted = (strcmp(vp, "true") == 0); }
        }
    }
    pclose(fp);
}

static void refresh_pipewire(MediaMgr *m) {
    refresh_pw_metadata(m);

    char def_sink[128] = {0}, def_src[128] = {0};
    if (m->meta_cur_sink[0]) {
        snprintf(def_sink, sizeof(def_sink), "%s", m->meta_cur_sink);
    } else {
        FILE *fp = popen("pactl get-default-sink 2>/dev/null", "r");
        if (fp) {
            if (fgets(def_sink, sizeof(def_sink), fp)) def_sink[strcspn(def_sink, "\r\n")] = '\0';
            pclose(fp);
        }
    }
    if (m->meta_cur_src[0]) {
        snprintf(def_src, sizeof(def_src), "%s", m->meta_cur_src);
    } else {
        FILE *fp = popen("pactl get-default-source 2>/dev/null", "r");
        if (fp) {
            if (fgets(def_src, sizeof(def_src), fp)) def_src[strcspn(def_src, "\r\n")] = '\0';
            pclose(fp);
        }
    }

    m->nsinks = 0;
    m->nsources = 0;
    m->nfmaps = 0;
    m->master_vol = 0.5;
    m->master_muted = false;
    m->src_vol = 1.0;
    m->src_muted = false;

    FILE *fp = popen("LC_ALL=C pactl list sinks 2>/dev/null", "r");
    if (fp) {
        int cur_idx = -1;
        char pw_name[128] = {0}, desc[128] = {0};
        double vol = 1.0;
        bool muted = false, is_virtual = false;
        char line[512];
        while (1) {
            bool eof = (fgets(line, sizeof(line), fp) == NULL);
            bool nb = (!eof && strncmp(line, "Sink #", 6) == 0);
            if ((eof || nb) && cur_idx >= 0) {
                if (strncmp(pw_name, "effect_input.pweq.", 18) == 0 && m->nfmaps < MAX_SINKS) {
                    EqFilterMap *fm = &m->fmaps[m->nfmaps++];
                    fm->virtual_sink_idx = cur_idx;
                    snprintf(fm->slug, sizeof(fm->slug), "%.95s", pw_name + 18);
                    fm->hw_sink_idx = -1;
                }
                bool skip = is_virtual ||
                            strstr(pw_name, "effect_input.pweq") != NULL ||
                            strstr(pw_name, "effect_output.pweq") != NULL;
                if (!skip && m->nsinks < MAX_SINKS) {
                    MediaSink *s = &m->sinks[m->nsinks++];
                    memset(s, 0, sizeof(*s));
                    s->idx = cur_idx;
                    snprintf(s->pw_name, sizeof(s->pw_name), "%s", pw_name);
                    snprintf(s->name, sizeof(s->name), "%.95s", desc[0] ? desc : pw_name);
                    clean_device_name(s->name);
                    s->vol = vol;
                    s->muted = muted;
                    s->is_bt = (strncmp(pw_name, "bluez_", 6) == 0);
                    s->is_default = (def_sink[0] && strcmp(def_sink, pw_name) == 0);
                    if (s->is_default) { m->master_vol = vol; m->master_muted = muted; }
                }
                cur_idx = -1; pw_name[0] = '\0'; desc[0] = '\0'; vol = 1.0; muted = false; is_virtual = false;
            }
            if (eof) break;
            if (nb) {
                cur_idx = atoi(line + 6);
            } else if (cur_idx >= 0) {
                char *p = line;
                while (*p == '\t' || *p == ' ') p++;
                if (strncmp(p, "Name: ", 6) == 0) {
                    snprintf(pw_name, sizeof(pw_name), "%s", p + 6);
                    pw_name[strcspn(pw_name, "\r\n")] = '\0';
                } else if (strncmp(p, "Description: ", 13) == 0) {
                    snprintf(desc, sizeof(desc), "%s", p + 13);
                    desc[strcspn(desc, "\r\n")] = '\0';
                } else if (strncmp(p, "Mute: yes", 9) == 0) {
                    muted = true;
                } else if (strncmp(p, "Volume: ", 8) == 0) {
                    vol = parse_vol_pct(p);
                } else if (strstr(p, "node.virtual = \"true\"") && strncmp(pw_name, "wllink_", 7) != 0) {
                    is_virtual = true;
                }
            }
        }
        pclose(fp);
    }

    /* Input sources (microphones) */
    fp = popen("LC_ALL=C pactl list sources 2>/dev/null", "r");
    if (fp) {
        int cur_idx = -1;
        char pw_name[128] = {0}, desc[128] = {0};
        double vol = 1.0;
        bool muted = false, is_virtual = false;
        char line[512];
        while (1) {
            bool eof = (fgets(line, sizeof(line), fp) == NULL);
            bool nb = (!eof && strncmp(line, "Source #", 8) == 0);
            if ((eof || nb) && cur_idx >= 0) {
                bool skip = is_virtual ||
                            strstr(pw_name, ".monitor") != NULL ||
                            strstr(pw_name, "effect_input.pweq") != NULL ||
                            strstr(pw_name, "effect_output.pweq") != NULL;
                if (!skip && m->nsources < MAX_SINKS) {
                    MediaSink *s = &m->sources[m->nsources++];
                    memset(s, 0, sizeof(*s));
                    s->idx = cur_idx;
                    snprintf(s->pw_name, sizeof(s->pw_name), "%s", pw_name);
                    snprintf(s->name, sizeof(s->name), "%.95s", desc[0] ? desc : pw_name);
                    clean_device_name(s->name);
                    s->vol = vol;
                    s->muted = muted;
                    s->is_bt = (strncmp(pw_name, "bluez_", 6) == 0);
                    s->is_default = (def_src[0] && strcmp(def_src, pw_name) == 0);
                    if (s->is_default) { m->src_vol = vol; m->src_muted = muted; }
                }
                cur_idx = -1; pw_name[0] = '\0'; desc[0] = '\0'; vol = 1.0; muted = false; is_virtual = false;
            }
            if (eof) break;
            if (nb) {
                cur_idx = atoi(line + 8);
            } else if (cur_idx >= 0) {
                char *p = line;
                while (*p == '\t' || *p == ' ') p++;
                if (strncmp(p, "Name: ", 6) == 0) {
                    snprintf(pw_name, sizeof(pw_name), "%s", p + 6);
                    pw_name[strcspn(pw_name, "\r\n")] = '\0';
                } else if (strncmp(p, "Description: ", 13) == 0) {
                    snprintf(desc, sizeof(desc), "%s", p + 13);
                    desc[strcspn(desc, "\r\n")] = '\0';
                } else if (strncmp(p, "Mute: yes", 9) == 0) {
                    muted = true;
                } else if (strncmp(p, "Volume: ", 8) == 0) {
                    vol = parse_vol_pct(p);
                } else if (strstr(p, "node.virtual = \"true\"") && strncmp(pw_name, "wllink_", 7) != 0) {
                    is_virtual = true;
                }
            }
        }
        pclose(fp);
    }

    m->napps = 0;
    fp = popen("LC_ALL=C pactl list sink-inputs 2>/dev/null", "r");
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
                    for (int fi = 0; fi < m->nfmaps; fi++) {
                        if (strcmp(m->fmaps[fi].slug, slug) == 0) m->fmaps[fi].hw_sink_idx = cur_sink;
                    }
                } else if (!is_virtual) {
                    const char *lbl = app_name[0] ? app_name : (media_name[0] ? media_name : "Stream");
                    char akey[48];
                    norm_app_key(lbl, akey, sizeof(akey));
                    MediaApp *ex = NULL;
                    for (int k = 0; k < m->napps; k++) {
                        if (strcmp(m->apps[k].app_key, akey) == 0) { ex = &m->apps[k]; break; }
                    }
                    if (ex) {
                        if (ex->nstreams < MAX_APP_STREAMS) {
                            int idx = ex->nstreams++;
                            ex->ids[idx] = cur_id;
                            ex->node_ids[idx] = cur_nid;
                            ex->raw_sinks[idx] = cur_sink;
                        }
                    } else if (m->napps < MAX_APPS) {
                        MediaApp *a = &m->apps[m->napps++];
                        memset(a, 0, sizeof(*a));
                        a->ids[0] = cur_id;
                        a->node_ids[0] = cur_nid;
                        a->raw_sinks[0] = cur_sink;
                        a->nstreams = 1;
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
            if (nb) {
                cur_id = atoi(line + 12);
            } else if (cur_id >= 0) {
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

    for (int i = 0; i < m->napps; i++) {
        m->apps[i].sink_idx = sink_pos_by_id(m, m->apps[i].raw_sinks[0]);
        for (int r = 0; r < m->nrules; r++) {
            if (strcmp(m->rules[r].app_key, m->apps[i].app_key) == 0 && m->rules[r].route_pw[0]) {
                m->apps[i].pinned = true;
                break;
            }
        }
    }

    /* Unify MPRIS players directly into Applications (paused players stay controllable!) */
    for (int p = 0; p < m->nplayers; p++) {
        MprisPlayer *mp = &m->players[p];
        int match = -1;
        for (int a = 0; a < m->napps; a++) {
            if (m->apps[a].mp_idx < 0 && strcmp(m->apps[a].app_key, mp->app_key) == 0) {
                match = a;
                break;
            }
        }
        if (match >= 0) {
            m->apps[match].mp_idx = p;
        } else if (m->napps < MAX_APPS) {
            MediaApp *a = &m->apps[m->napps++];
            memset(a, 0, sizeof(*a));
            a->nstreams = 0;
            a->mp_idx = p;
            a->sink_idx = default_sink_pos(m);
            a->vol = 1.0;
            a->muted = false;
            snprintf(a->name, sizeof(a->name), "%.95s", mp->app);
            snprintf(a->app_key, sizeof(a->app_key), "%.47s", mp->app_key);
            for (int r = 0; r < m->nrules; r++) {
                if (strcmp(m->rules[r].app_key, a->app_key) == 0) {
                    if (m->rules[r].route_pw[0]) {
                        int si = sink_pos_by_pw_name(m, m->rules[r].route_pw);
                        if (si >= 0) { a->sink_idx = si; a->pinned = true; }
                    }
                    if (m->rules[r].has_vol) a->vol = m->rules[r].vol;
                    if (m->rules[r].has_mute) a->muted = m->rules[r].muted;
                    break;
                }
            }
        }
    }
}

static uint8_t clamp_pct(double v) {
    long p = llround(v * 100.0);
    if (p < 0) p = 0;
    if (p > 150) p = 150;
    return (uint8_t)p;
}

static size_t put_str(uint8_t *buf, size_t cap, size_t pos, const char *s, size_t max_len) {
    size_t l = s ? strlen(s) : 0;
    if (l > max_len) l = max_len;
    if (l > 250) l = 250;
    if (pos + 1U + l > cap) return pos;
    buf[pos++] = (uint8_t)l;
    if (l > 0) memcpy(buf + pos, s, l);
    return pos + l;
}

static void push_media_state(MediaMgr *m, bool force) {
    if (!m->watching || !m->send_cb) return;

    uint8_t buf[8192];
    uint8_t hbuf[8192]; /* identical to buf, with pos_ms zeroed so passive playback doesn't spam packets */
    size_t pos = 0;
    size_t pos_offs[MAX_APPS];
    uint32_t cur_pos[MAX_APPS];
    bool cur_play[MAX_APPS];

    buf[pos++] = MEDIA_STATE;
    buf[pos++] = clamp_pct(m->master_vol);
    buf[pos++] = m->master_muted ? 1 : 0;

    uint8_t ns = (uint8_t)(m->nsinks < 32 ? m->nsinks : 32);
    buf[pos++] = ns;
    for (int i = 0; i < ns; i++) {
        if (pos + 3U > sizeof(buf)) break;
        const MediaSink *s = &m->sinks[i];
        uint8_t fl = (s->is_default ? 1U : 0U) | (s->is_bt ? 2U : 0U);
        buf[pos++] = fl;
        buf[pos++] = clamp_pct(s->vol);
        pos = put_str(buf, sizeof(buf), pos, s->name, 64);
    }

    uint8_t na = (uint8_t)(m->napps < MAX_APPS ? m->napps : MAX_APPS);
    buf[pos++] = na;
    for (int i = 0; i < na; i++) {
        if (pos + 16U > sizeof(buf)) break;
        const MediaApp *a = &m->apps[i];
        const MprisPlayer *mp = (a->mp_idx >= 0 && a->mp_idx < m->nplayers) ? &m->players[a->mp_idx] : NULL;
        uint8_t fl = (a->muted ? 1U : 0U) |
                     (a->nstreams > 0 ? 2U : 0U) |
                     (mp ? 4U : 0U) |
                     ((mp && mp->is_playing) ? 8U : 0U) |
                     (a->pinned ? 16U : 0U) |
                     ((mp && mp->can_prev) ? 32U : 0U) |
                     ((mp && mp->can_next) ? 64U : 0U) |
                     ((mp && mp->can_seek) ? 128U : 0U);
        buf[pos++] = fl;
        buf[pos++] = clamp_pct(a->vol);
        buf[pos++] = (a->sink_idx >= 0 && a->sink_idx < ns) ? (uint8_t)a->sink_idx : 255U;
        pos_offs[i] = pos;
        cur_pos[i] = mp ? mp->pos_ms : 0U;
        cur_play[i] = (mp && mp->is_playing);
        wl_put_u32(buf + pos, cur_pos[i]);
        pos += 4U;
        wl_put_u32(buf + pos, mp ? mp->dur_ms : 0U);
        pos += 4U;
        pos = put_str(buf, sizeof(buf), pos, a->name, 48);
        pos = put_str(buf, sizeof(buf), pos, mp ? mp->title : "", 96);
        pos = put_str(buf, sizeof(buf), pos, mp ? mp->artist : "", 64);
    }

    /* Input (microphone) section */
    if (pos + 3U <= sizeof(buf)) {
        buf[pos++] = clamp_pct(m->src_vol);
        buf[pos++] = m->src_muted ? 1 : 0;
        uint8_t nsrc = (uint8_t)(m->nsources < 32 ? m->nsources : 32);
        buf[pos++] = nsrc;
        for (int i = 0; i < nsrc; i++) {
            if (pos + 3U > sizeof(buf)) break;
            const MediaSink *s = &m->sources[i];
            uint8_t fl = (s->is_default ? 1U : 0U) | (s->is_bt ? 2U : 0U);
            buf[pos++] = fl;
            buf[pos++] = clamp_pct(s->vol);
            pos = put_str(buf, sizeof(buf), pos, s->name, 64);
        }
    }

    memcpy(hbuf, buf, pos);
    for (int i = 0; i < na; i++) {
        if (pos_offs[i] + 4U <= pos) memset(hbuf + pos_offs[i], 0, 4U);
    }

    uint8_t h[32];
    crypto_hash_sha256(h, hbuf, pos);
    double now = media_now_ms();
    bool pos_drifted = false;
    if (!force && m->has_last_hash && memcmp(h, m->last_hash, 32) == 0 && m->last_sent_napps == na) {
        double dt = now - m->last_push_ms;
        if (dt < 0.0) dt = 0.0;
        for (int i = 0; i < na; i++) {
            double expected = (double)m->last_sent_pos_ms[i] + (m->last_sent_playing[i] ? dt : 0.0);
            if (fabs((double)cur_pos[i] - expected) > 2200.0) {
                pos_drifted = true;
                break;
            }
        }
        if (!pos_drifted) return;
    }

    memcpy(m->last_hash, h, 32);
    m->has_last_hash = true;
    m->last_sent_napps = na;
    m->last_push_ms = now;
    for (int i = 0; i < na; i++) {
        m->last_sent_pos_ms[i] = cur_pos[i];
        m->last_sent_playing[i] = cur_play[i];
    }
    m->send_cb(m->ud, buf, pos);
}

static void full_refresh_and_push(MediaMgr *m, bool force) {
    if (!m->watching) return;
    bool was_seek = m->seek_dirty;
    refresh_mpris(m);
    refresh_pipewire(m);
    m->last_refresh_ms = media_now_ms();
    m->bus_dirty = false;
    m->seek_dirty = false;
    push_media_state(m, force || was_seek);
}

/* ---------- Public API ---------- */

MediaMgr *media_create(MediaSendCb send_cb, void *ud) {
    MediaMgr *m = calloc(1, sizeof(*m));
    if (!m) return NULL;
    m->send_cb = send_cb;
    m->ud = ud;
    return m;
}

void media_destroy(MediaMgr *m) {
    if (!m) return;
    media_set_watch(m, false);
    free(m);
}

void media_set_watch(MediaMgr *m, bool enable) {
    if (!m) return;
    if (enable == m->watching) {
        if (enable) full_refresh_and_push(m, true);
        return;
    }
    if (!enable) {
        m->watching = false;
        m->bus_dirty = false;
        m->seek_dirty = false;
        m->has_last_hash = false;
        m->next_refresh_ms = 0.0;
        if (m->slot_props)  { sd_bus_slot_unref(m->slot_props);  m->slot_props = NULL; }
        if (m->slot_seeked) { sd_bus_slot_unref(m->slot_seeked); m->slot_seeked = NULL; }
        if (m->slot_names)  { sd_bus_slot_unref(m->slot_names);  m->slot_names = NULL; }
        if (m->bus) { sd_bus_flush_close_unref(m->bus); m->bus = NULL; }
        return;
    }

    m->watching = true;
    m->has_last_hash = false;
    if (sd_bus_open_user(&m->bus) >= 0 && m->bus) {
        (void)sd_bus_match_signal(m->bus, &m->slot_props, NULL,
                                  "/org/mpris/MediaPlayer2",
                                  "org.freedesktop.DBus.Properties",
                                  "PropertiesChanged", on_bus_signal, m);
        (void)sd_bus_match_signal(m->bus, &m->slot_seeked, NULL,
                                  "/org/mpris/MediaPlayer2",
                                  "org.mpris.MediaPlayer2.Player",
                                  "Seeked", on_seeked_signal, m);
        (void)sd_bus_match_signal(m->bus, &m->slot_names,
                                  "org.freedesktop.DBus",
                                  "/org/freedesktop/DBus",
                                  "org.freedesktop.DBus",
                                  "NameOwnerChanged", on_name_owner_changed, m);
        sd_bus_flush(m->bus);
    }
    full_refresh_and_push(m, true);
}

bool media_watching(const MediaMgr *m) {
    return m && m->watching;
}

int media_get_bus_fd(const MediaMgr *m) {
    return (m && m->watching && m->bus) ? sd_bus_get_fd(m->bus) : -1;
}

void media_on_bus_event(MediaMgr *m) {
    if (!m || !m->watching || !m->bus) return;
    while (sd_bus_process(m->bus, NULL) > 0) {}
    if (m->bus_dirty) {
        full_refresh_and_push(m, false);
    }
}

void media_tick(MediaMgr *m) {
    if (!m || !m->watching) return;
    double now = media_now_ms();
    if (m->next_refresh_ms > 0.0 && now >= m->next_refresh_ms) {
        m->next_refresh_ms = 0.0;
        full_refresh_and_push(m, false);
        return;
    }
    if (now - m->last_refresh_ms >= 1500.0) {
        full_refresh_and_push(m, false);
    }
}

void media_on_packet(MediaMgr *m, const uint8_t *pkt, size_t len) {
    if (!m || !pkt || len < 1) return;
    uint8_t op = pkt[0];

    if (op == MEDIA_WATCH && len >= 2) {
        media_set_watch(m, pkt[1] != 0);
        return;
    }
    if (!m->watching) return;

    if (op == MEDIA_SINK_VOL && len >= 2) {
        int pct = pkt[1];
        if (pct > 150) pct = 150;
        double v = pct / 100.0;
        if (m->master_muted && pct > 0) {
            char *mu[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "0", NULL };
            run_cmd_wait(mu);
            m->master_muted = false;
            for (int i = 0; i < m->nsinks; i++) {
                if (m->sinks[i].is_default) m->sinks[i].muted = false;
            }
        }
        char vb[16];
        snprintf(vb, sizeof(vb), "%.2f", v);
        char *av[] = { "wpctl", "set-volume", "-l", "1.5", "@DEFAULT_AUDIO_SINK@", vb, NULL };
        run_cmd_wait(av);
        m->master_vol = v;
        for (int i = 0; i < m->nsinks; i++) {
            if (m->sinks[i].is_default) m->sinks[i].vol = v;
        }
        push_media_state(m, false);
    } else if (op == MEDIA_SINK_MUTE && len >= 2) {
        bool mu = (pkt[1] != 0);
        char *av[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", mu ? "1" : "0", NULL };
        run_cmd_wait(av);
        m->master_muted = mu;
        for (int i = 0; i < m->nsinks; i++) {
            if (m->sinks[i].is_default) m->sinks[i].muted = mu;
        }
        push_media_state(m, false);
    } else if (op == MEDIA_SET_SINK && len >= 2) {
        int idx = pkt[1];
        if (idx >= 0 && idx < m->nsinks) {
            char *av[] = { "pw-metadata", "-n", "default", "0", "session.override.audio.sink",
                           m->sinks[idx].pw_name, "Spa:String", NULL };
            run_cmd_wait(av);
            for (int i = 0; i < m->nsinks; i++) m->sinks[i].is_default = (i == idx);
            m->master_vol = m->sinks[idx].vol;
            m->master_muted = m->sinks[idx].muted;
            for (int i = 0; i < m->napps; i++) {
                if (!m->apps[i].pinned) m->apps[i].sink_idx = idx;
            }
            push_media_state(m, false);
            m->next_refresh_ms = media_now_ms() + 250.0;
        }
    } else if (op == MEDIA_APP_VOL && len >= 3) {
        int ai = pkt[1], pct = pkt[2];
        if (pct > 150) pct = 150;
        if (ai >= 0 && ai < m->napps) {
            MediaApp *a = &m->apps[ai];
            bool unmute = (a->muted && pct > 0);
            if (unmute) {
                a->muted = false;
                save_app_meta("mute", a->app_key, "false");
            }
            a->vol = pct / 100.0;
            char vb[16], pb[16];
            snprintf(vb, sizeof(vb), "%.2f", a->vol);
            snprintf(pb, sizeof(pb), "%d%%", pct);
            save_app_meta("vol", a->app_key, vb);
            for (int k = 0; k < a->nstreams; k++) {
                if (a->ids[k] >= 0) {
                    char idb[16];
                    snprintf(idb, sizeof(idb), "%d", a->ids[k]);
                    if (unmute) {
                        char *mu[] = { "pactl", "set-sink-input-mute", idb, "0", NULL };
                        run_cmd_wait(mu);
                    }
                    char *av[] = { "pactl", "set-sink-input-volume", idb, pb, NULL };
                    run_cmd_wait(av);
                }
            }
            push_media_state(m, false);
        }
    } else if (op == MEDIA_APP_MUTE && len >= 3) {
        int ai = pkt[1];
        bool mu = (pkt[2] != 0);
        if (ai >= 0 && ai < m->napps) {
            MediaApp *a = &m->apps[ai];
            a->muted = mu;
            save_app_meta("mute", a->app_key, mu ? "true" : "false");
            for (int k = 0; k < a->nstreams; k++) {
                if (a->ids[k] >= 0) {
                    char idb[16];
                    snprintf(idb, sizeof(idb), "%d", a->ids[k]);
                    char *av[] = { "pactl", "set-sink-input-mute", idb, mu ? "1" : "0", NULL };
                    run_cmd_wait(av);
                }
            }
            push_media_state(m, false);
        }
    } else if (op == MEDIA_APP_ROUTE && len >= 3) {
        int ai = pkt[1], si = pkt[2];
        if (ai >= 0 && ai < m->napps) {
            MediaApp *a = &m->apps[ai];
            char key[96];
            snprintf(key, sizeof(key), "app.route.%s", a->app_key);
            if (si == 255) {
                a->pinned = false;
                char *clr[] = { "pw-metadata", "-n", "default", "-d", "0", key, NULL };
                run_cmd_wait(clr);
                for (int k = 0; k < a->nstreams; k++) {
                    if (a->node_ids[k] >= 0) {
                        char nid[16];
                        snprintf(nid, sizeof(nid), "%d", a->node_ids[k]);
                        char *c1[] = { "pw-metadata", "-n", "default", "-d", nid, "target.object", NULL };
                        char *c2[] = { "pw-metadata", "-n", "default", "-d", nid, "target.node", NULL };
                        run_cmd_wait(c1);
                        run_cmd_wait(c2);
                    }
                }
                a->sink_idx = default_sink_pos(m);
            } else if (si >= 0 && si < m->nsinks) {
                MediaSink *snk = &m->sinks[si];
                a->pinned = true;
                a->sink_idx = si;
                char *sav[] = { "pw-metadata", "-n", "default", "0", key, snk->pw_name, "Spa:String", NULL };
                run_cmd_wait(sav);
                for (int k = 0; k < a->nstreams; k++) {
                    if (a->node_ids[k] >= 0) {
                        char nid[16];
                        snprintf(nid, sizeof(nid), "%d", a->node_ids[k]);
                        char *c1[] = { "pw-metadata", "-n", "default", "-d", nid, "target.node", NULL };
                        char *c2[] = { "pw-metadata", "-n", "default", nid, "target.object", snk->pw_name, "Spa:String", NULL };
                        run_cmd_wait(c1);
                        run_cmd_wait(c2);
                    }
                }
            }
            push_media_state(m, false);
            m->next_refresh_ms = media_now_ms() + 300.0;
        }
    } else if (op == MEDIA_PLAYER_CMD && len >= 3) {
        int ai = pkt[1], cmd = pkt[2];
        if (m->bus && ai >= 0 && ai < m->napps) {
            MediaApp *a = &m->apps[ai];
            if (a->mp_idx >= 0 && a->mp_idx < m->nplayers) {
                MprisPlayer *mp = &m->players[a->mp_idx];
                const char *method = NULL;
                bool reset_to_zero = false;
                if (cmd == 0) method = "PlayPause";
                else if (cmd == 1) {
                    if (mp->can_prev) method = "Previous";
                    else if (mp->can_seek) reset_to_zero = true;
                } else if (cmd == 2) {
                    if (mp->can_next) method = "Next";
                } else if (cmd == 3) {
                    method = "Stop";
                }

                if (method) {
                    (void)sd_bus_call_method_async(m->bus, NULL, mp->bus_name,
                                                   "/org/mpris/MediaPlayer2",
                                                   "org.mpris.MediaPlayer2.Player",
                                                   method, NULL, NULL, "");
                    sd_bus_flush(m->bus);
                    m->next_refresh_ms = media_now_ms() + 180.0;
                } else if (reset_to_zero) {
                    if (mp->track_id[0]) {
                        (void)sd_bus_call_method_async(m->bus, NULL, mp->bus_name,
                                                       "/org/mpris/MediaPlayer2",
                                                       "org.mpris.MediaPlayer2.Player",
                                                       "SetPosition", NULL, NULL, "ox",
                                                       mp->track_id, (int64_t)0);
                    } else {
                        int64_t back_us = -(int64_t)mp->pos_ms * 1000LL;
                        (void)sd_bus_call_method_async(m->bus, NULL, mp->bus_name,
                                                       "/org/mpris/MediaPlayer2",
                                                       "org.mpris.MediaPlayer2.Player",
                                                       "Seek", NULL, NULL, "x", back_us);
                    }
                    mp->pos_ms = 0;
                    sd_bus_flush(m->bus);
                    push_media_state(m, true);
                    m->next_refresh_ms = media_now_ms() + 200.0;
                }
            }
        }
    } else if (op == MEDIA_PLAYER_SEEK && len >= 6) {
        int ai = pkt[1];
        uint32_t target_ms = wl_get_u32(pkt + 2);
        if (m->bus && ai >= 0 && ai < m->napps) {
            MediaApp *a = &m->apps[ai];
            if (a->mp_idx >= 0 && a->mp_idx < m->nplayers) {
                MprisPlayer *mp = &m->players[a->mp_idx];
                if (mp->can_seek) {
                    if (mp->dur_ms > 0 && target_ms > mp->dur_ms) target_ms = mp->dur_ms;
                    if (mp->track_id[0]) {
                        (void)sd_bus_call_method_async(m->bus, NULL, mp->bus_name,
                                                       "/org/mpris/MediaPlayer2",
                                                       "org.mpris.MediaPlayer2.Player",
                                                       "SetPosition", NULL, NULL, "ox",
                                                       mp->track_id, (int64_t)target_ms * 1000LL);
                    } else {
                        int64_t delta_us = ((int64_t)target_ms - (int64_t)mp->pos_ms) * 1000LL;
                        (void)sd_bus_call_method_async(m->bus, NULL, mp->bus_name,
                                                       "/org/mpris/MediaPlayer2",
                                                       "org.mpris.MediaPlayer2.Player",
                                                       "Seek", NULL, NULL, "x", delta_us);
                    }
                    mp->pos_ms = target_ms;
                    sd_bus_flush(m->bus);
                    push_media_state(m, true);
                    m->next_refresh_ms = media_now_ms() + 220.0;
                }
            }
        }
    } else if (op == MEDIA_SRC_VOL && len >= 2) {
        int pct = pkt[1];
        if (pct > 150) pct = 150;
        double v = pct / 100.0;
        if (m->src_muted && pct > 0) {
            char *mu[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SOURCE@", "0", NULL };
            run_cmd_wait(mu);
            m->src_muted = false;
            for (int i = 0; i < m->nsources; i++) {
                if (m->sources[i].is_default) m->sources[i].muted = false;
            }
        }
        char vb[16];
        snprintf(vb, sizeof(vb), "%.2f", v);
        char *av[] = { "wpctl", "set-volume", "-l", "1.5", "@DEFAULT_AUDIO_SOURCE@", vb, NULL };
        run_cmd_wait(av);
        m->src_vol = v;
        for (int i = 0; i < m->nsources; i++) {
            if (m->sources[i].is_default) m->sources[i].vol = v;
        }
        push_media_state(m, false);
    } else if (op == MEDIA_SRC_MUTE && len >= 2) {
        bool mu = (pkt[1] != 0);
        char *av[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SOURCE@", mu ? "1" : "0", NULL };
        run_cmd_wait(av);
        m->src_muted = mu;
        for (int i = 0; i < m->nsources; i++) {
            if (m->sources[i].is_default) m->sources[i].muted = mu;
        }
        push_media_state(m, false);
    } else if (op == MEDIA_SET_SRC && len >= 2) {
        int idx = pkt[1];
        if (idx >= 0 && idx < m->nsources) {
            char *av[] = { "pw-metadata", "-n", "default", "0", "session.override.audio.source",
                           m->sources[idx].pw_name, "Spa:String", NULL };
            run_cmd_wait(av);
            for (int i = 0; i < m->nsources; i++) m->sources[i].is_default = (i == idx);
            m->src_vol = m->sources[idx].vol;
            m->src_muted = m->sources[idx].muted;
            push_media_state(m, false);
            m->next_refresh_ms = media_now_ms() + 250.0;
        }
    }
}
