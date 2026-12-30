#define _GNU_SOURCE
#include "audio_cfg.h"
#include "util.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

static void clean_dev_label(char *s) {
    if (strstr(s, "Family 17h") || strstr(s, "HD Audio Controller") ||
        strcmp(s, "Built-in Audio Analog Stereo") == 0) {
        snprintf(s, 96, "Built-in Audio");
    } else if (strstr(s, "Renoir") && strstr(s, "HDMI")) {
        snprintf(s, 96, "HDMI / DisplayPort");
    } else if (strstr(s, "wllink") && strstr(s, "speaker")) {
        snprintf(s, 96, "Phone Speaker");
    }
}

static void shorten_prof_desc(const char *raw, char *out, size_t sz) {
    if (!raw || !*raw) { snprintf(out, sz, "Unknown"); return; }
    if (strcmp(raw, "Off") == 0) { snprintf(out, sz, "Off"); return; }
    if (strstr(raw, "A2DP Sink")) {
        const char *c = strstr(raw, "codec ");
        if (c) {
            c += 6;
            const char *e = strchr(c, ')');
            int l = e ? (int)(e - c) : (int)strlen(c);
            if (l > 0 && l < 40) { snprintf(out, sz, "A2DP · %.*s", l, c); return; }
        }
        snprintf(out, sz, "A2DP Stereo");
        return;
    }
    if (strstr(raw, "Headset Head Unit")) {
        const char *c = strstr(raw, "codec ");
        if (c) {
            c += 6;
            const char *e = strchr(c, ')');
            int l = e ? (int)(e - c) : (int)strlen(c);
            if (l > 0 && l < 40) { snprintf(out, sz, "Handsfree · %.*s", l, c); return; }
        }
        snprintf(out, sz, "Handsfree Mic");
        return;
    }
    if (strstr(raw, "Analog Stereo Duplex")) { snprintf(out, sz, "Analog Duplex"); return; }
    if (strstr(raw, "Analog Stereo Output")) { snprintf(out, sz, "Analog Out"); return; }
    if (strstr(raw, "Analog Stereo Input"))  { snprintf(out, sz, "Analog In"); return; }
    if (strstr(raw, "Pro Audio")) { snprintf(out, sz, "Pro Audio"); return; }
    snprintf(out, sz, "%.63s", raw);
}

static void parse_json_name_field(const char *v, char *out, size_t sz) {
    const char *p = strstr(v, "\"name\":\"");
    if (!p) p = strstr(v, "\"name\": \"");
    if (!p) { out[0] = '\0'; return; }
    p = strchr(p + 6, '"');
    if (!p) { out[0] = '\0'; return; }
    p++;
    const char *e = strchr(p, '"');
    if (!e) { out[0] = '\0'; return; }
    size_t l = (size_t)(e - p);
    if (l >= sz) l = sz - 1;
    memcpy(out, p, l);
    out[l] = '\0';
}

static int parse_vol_pct(yyjson_val *vol_obj) {
    if (!yyjson_is_obj(vol_obj)) return 0;
    size_t idx, max;
    yyjson_val *k, *v;
    int sum = 0, cnt = 0;
    yyjson_obj_foreach(vol_obj, idx, max, k, v) {
        const char *ps = yyjson_get_str(yyjson_obj_get(v, "value_percent"));
        if (ps) { sum += atoi(ps); cnt++; }
    }
    return cnt > 0 ? sum / cnt : 0;
}

static void load_pw_metadata(AudioCfgState *as, char cur_snk[128], char cfg_snk[128],
                             char cur_src[128], char cfg_src[128]) {
    cur_snk[0] = cfg_snk[0] = cur_src[0] = cfg_src[0] = '\0';
    as->n_saved_routes = 0;
    char *av[] = { "pw-metadata", "-n", "default", NULL };
    char *raw = util_run_capture_argv(av);
    if (!raw) return;

    char *save = NULL;
    for (char *line = strtok_r(raw, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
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

        if (strcmp(kp, "default.audio.sink") == 0) parse_json_name_field(vp, cur_snk, 128);
        else if (strcmp(kp, "default.configured.audio.sink") == 0) parse_json_name_field(vp, cfg_snk, 128);
        else if (strcmp(kp, "default.audio.source") == 0) parse_json_name_field(vp, cur_src, 128);
        else if (strcmp(kp, "default.configured.audio.source") == 0) parse_json_name_field(vp, cfg_src, 128);
        else if (strncmp(kp, "app.route.", 10) == 0 && kp[10] && as->n_saved_routes < MAX_SAVED_ROUTES) {
            SavedAppRoute *r = &as->saved_routes[as->n_saved_routes++];
            memset(r, 0, sizeof(*r));
            snprintf(r->app_key, sizeof(r->app_key), "%.63s", kp + 10);
            snprintf(r->sink_pw, sizeof(r->sink_pw), "%.127s", vp);
            snprintf(r->sink_label, sizeof(r->sink_label), "%.95s", vp);
        }
    }
    free(raw);
}

static void load_nodes(AudioDev *arr, int *n_out, int *cur_idx_out, const char *list_kind,
                       const char *active_pw, const char *saved_pw, bool skip_monitors) {
    *n_out = 0;
    *cur_idx_out = -1;
    char *av[] = { "pactl", "-f", "json", "list", (char *)list_kind, NULL };
    char *raw = util_run_capture_argv(av);
    if (!raw) return;
    yyjson_doc *doc = yyjson_read(raw, strlen(raw), 0);
    free(raw);
    if (!doc) return;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (yyjson_is_arr(root)) {
        size_t i, max;
        yyjson_val *it;
        yyjson_arr_foreach(root, i, max, it) {
            if (*n_out >= MAX_AUDIO_NODES) break;
            const char *name = yyjson_get_str(yyjson_obj_get(it, "name"));
            if (!name) continue;
            if (strncmp(name, "effect_input.pweq.", 18) == 0) continue;
            if (skip_monitors && strstr(name, ".monitor") != NULL) continue;
            const char *desc = yyjson_get_str(yyjson_obj_get(it, "description"));
            AudioDev *d = &arr[*n_out];
            memset(d, 0, sizeof(*d));
            d->idx = yyjson_get_int(yyjson_obj_get(it, "index"));
            snprintf(d->pw_name, sizeof(d->pw_name), "%.127s", name);
            snprintf(d->label, sizeof(d->label), "%.95s", (desc && *desc) ? desc : name);
            clean_dev_label(d->label);
            d->vol_pct = parse_vol_pct(yyjson_obj_get(it, "volume"));
            d->muted = yyjson_get_bool(yyjson_obj_get(it, "mute"));
            d->is_active = (active_pw[0] && strcmp(name, active_pw) == 0);
            d->is_saved_default = (saved_pw[0] && strcmp(name, saved_pw) == 0);
            if (d->is_active) *cur_idx_out = *n_out;
            (*n_out)++;
        }
    }
    yyjson_doc_free(doc);
    if (*cur_idx_out < 0 && *n_out > 0) {
        *cur_idx_out = 0;
        arr[0].is_active = true;
    }
}

static void load_cards(AudioCfgState *as) {
    as->n_cards = 0;
    char *av[] = { "pactl", "-f", "json", "list", "cards", NULL };
    char *raw = util_run_capture_argv(av);
    if (!raw) return;
    yyjson_doc *doc = yyjson_read(raw, strlen(raw), 0);
    free(raw);
    if (!doc) return;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (yyjson_is_arr(root)) {
        size_t i, max;
        yyjson_val *it;
        yyjson_arr_foreach(root, i, max, it) {
            if (as->n_cards >= MAX_AUDIO_CARDS) break;
            const char *name = yyjson_get_str(yyjson_obj_get(it, "name"));
            if (!name) continue;
            yyjson_val *props = yyjson_obj_get(it, "properties");
            const char *desc = yyjson_get_str(yyjson_obj_get(props, "device.description"));
            const char *act = yyjson_get_str(yyjson_obj_get(it, "active_profile"));
            AudioCardInfo *c = &as->cards[as->n_cards];
            memset(c, 0, sizeof(*c));
            snprintf(c->name, sizeof(c->name), "%.127s", name);
            snprintf(c->label, sizeof(c->label), "%.95s", (desc && *desc) ? desc : name);
            clean_dev_label(c->label);
            c->is_bt = (strncmp(name, "bluez_card.", 11) == 0);
            if (act) snprintf(c->active_prof, sizeof(c->active_prof), "%.63s", act);

            yyjson_val *profs = yyjson_obj_get(it, "profiles");
            if (yyjson_is_obj(profs)) {
                size_t pi, pmax;
                yyjson_val *pk, *pv;
                yyjson_obj_foreach(profs, pi, pmax, pk, pv) {
                    if (c->n_profs >= MAX_CARD_PROFS) break;
                    if (!yyjson_get_bool(yyjson_obj_get(pv, "available"))) continue;
                    const char *pn = yyjson_get_str(pk);
                    const char *pd = yyjson_get_str(yyjson_obj_get(pv, "description"));
                    if (!pn) continue;
                    snprintf(c->prof_names[c->n_profs], 64, "%.63s", pn);
                    shorten_prof_desc(pd ? pd : pn, c->prof_labels[c->n_profs], 64);
                    if (act && strcmp(pn, act) == 0) {
                        memcpy(c->active_prof_label, c->prof_labels[c->n_profs], 64);
                    }
                    c->n_profs++;
                }
            }
            if (!c->active_prof_label[0]) memcpy(c->active_prof_label, c->active_prof, sizeof(c->active_prof_label));
            if (c->n_profs > 1) as->n_cards++;
        }
    }
    yyjson_doc_free(doc);
}

static void load_streams(AudioCfgState *as) {
    as->n_streams = 0;
    char *av[] = { "pactl", "-f", "json", "list", "sink-inputs", NULL };
    char *raw = util_run_capture_argv(av);
    if (!raw) return;
    yyjson_doc *doc = yyjson_read(raw, strlen(raw), 0);
    free(raw);
    if (!doc) return;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (yyjson_is_arr(root)) {
        size_t i, max;
        yyjson_val *it;
        yyjson_arr_foreach(root, i, max, it) {
            if (as->n_streams >= MAX_AUDIO_STREAMS) break;
            yyjson_val *props = yyjson_obj_get(it, "properties");
            const char *an = yyjson_get_str(yyjson_obj_get(props, "application.name"));
            const char *bn = yyjson_get_str(yyjson_obj_get(props, "application.process.binary"));
            const char *os = yyjson_get_str(yyjson_obj_get(props, "object.id"));
            if (!an && !bn) continue;
            if (an && strncmp(an, "Parametric EQ", 13) == 0) continue;

            AudioAppStream *st = &as->streams[as->n_streams++];
            memset(st, 0, sizeof(*st));
            st->input_idx = yyjson_get_int(yyjson_obj_get(it, "index"));
            st->node_id = os ? atoi(os) : -1;
            st->sink_idx = yyjson_get_int(yyjson_obj_get(it, "sink"));
            st->vol_pct = parse_vol_pct(yyjson_obj_get(it, "volume"));
            st->muted = yyjson_get_bool(yyjson_obj_get(it, "mute"));
            snprintf(st->app_name, sizeof(st->app_name), "%.63s", (an && *an) ? an : bn);
            const char *keysrc = (bn && *bn) ? bn : an;
            size_t j = 0;
            for (; keysrc[j] && j < 63; j++) {
                unsigned char ch = (unsigned char)keysrc[j];
                st->app_key[j] = (isalnum(ch) || ch == '-' || ch == '_') ? (char)tolower(ch) : '_';
            }
            st->app_key[j] = '\0';
            for (int r = 0; r < as->n_saved_routes; r++) {
                if (strcmp(as->saved_routes[r].app_key, st->app_key) == 0) { st->pinned = true; break; }
            }
        }
    }
    yyjson_doc_free(doc);
}

void audio_cfg_refresh(AudioCfgState *as) {
    if (!as) return;
    char cur_snk[128], cfg_snk[128], cur_src[128], cfg_src[128];
    load_pw_metadata(as, cur_snk, cfg_snk, cur_src, cfg_src);
    load_nodes(as->sinks, &as->n_sinks, &as->cur_sink_idx, "sinks", cur_snk, cfg_snk, false);
    load_nodes(as->sources, &as->n_sources, &as->cur_src_idx, "sources", cur_src, cfg_src, true);
    for (int r = 0; r < as->n_saved_routes; r++) {
        for (int s = 0; s < as->n_sinks; s++) {
            if (strcmp(as->saved_routes[r].sink_pw, as->sinks[s].pw_name) == 0) {
                memcpy(as->saved_routes[r].sink_label, as->sinks[s].label, sizeof(as->saved_routes[r].sink_label));
                break;
            }
        }
    }
    load_cards(as);
    load_streams(as);
    as->loaded = true;
}

void audio_set_sink_vol(AudioCfgState *as, int vol_pct) {
    if (!as || as->cur_sink_idx < 0 || as->cur_sink_idx >= as->n_sinks) return;
    if (vol_pct < 0) vol_pct = 0;
    if (vol_pct > 150) vol_pct = 150;
    AudioDev *d = &as->sinks[as->cur_sink_idx];
    if (d->vol_pct == vol_pct) return;
    d->vol_pct = vol_pct;
    char v[16];
    snprintf(v, sizeof(v), "%d%%", vol_pct);
    char *av[] = { "pactl", "set-sink-volume", d->pw_name, v, NULL };
    util_spawn_bg(av);
}

void audio_toggle_sink_mute(AudioCfgState *as) {
    if (!as || as->cur_sink_idx < 0 || as->cur_sink_idx >= as->n_sinks) return;
    AudioDev *d = &as->sinks[as->cur_sink_idx];
    d->muted = !d->muted;
    char *av[] = { "pactl", "set-sink-mute", d->pw_name, d->muted ? "1" : "0", NULL };
    util_spawn_bg(av);
}

void audio_select_sink(AudioCfgState *as, int arr_idx) {
    if (!as || arr_idx < 0 || arr_idx >= as->n_sinks) return;
    AudioDev *d = &as->sinks[arr_idx];
    char jv[192];
    snprintf(jv, sizeof(jv), "{\"name\":\"%s\"}", d->pw_name);
    char *av[] = { "pw-metadata", "-n", "default", "0", "default.audio.sink", jv, "Spa:String:JSON", NULL };
    util_spawn_bg(av);
    as->cur_sink_idx = arr_idx;
    for (int i = 0; i < as->n_sinks; i++) as->sinks[i].is_active = (i == arr_idx);
}

void audio_pin_default_sink(AudioCfgState *as, int arr_idx) {
    if (!as || arr_idx < 0 || arr_idx >= as->n_sinks) return;
    AudioDev *d = &as->sinks[arr_idx];
    char jv[192];
    snprintf(jv, sizeof(jv), "{\"name\":\"%s\"}", d->pw_name);
    char *av[] = { "pw-metadata", "-n", "default", "0", "default.configured.audio.sink", jv, "Spa:String:JSON", NULL };
    util_spawn_bg(av);
    for (int i = 0; i < as->n_sinks; i++) as->sinks[i].is_saved_default = (i == arr_idx);
}

void audio_set_src_vol(AudioCfgState *as, int vol_pct) {
    if (!as || as->cur_src_idx < 0 || as->cur_src_idx >= as->n_sources) return;
    if (vol_pct < 0) vol_pct = 0;
    if (vol_pct > 100) vol_pct = 100;
    AudioDev *d = &as->sources[as->cur_src_idx];
    if (d->vol_pct == vol_pct) return;
    d->vol_pct = vol_pct;
    char v[16];
    snprintf(v, sizeof(v), "%d%%", vol_pct);
    char *av[] = { "pactl", "set-source-volume", d->pw_name, v, NULL };
    util_spawn_bg(av);
}

void audio_toggle_src_mute(AudioCfgState *as) {
    if (!as || as->cur_src_idx < 0 || as->cur_src_idx >= as->n_sources) return;
    AudioDev *d = &as->sources[as->cur_src_idx];
    d->muted = !d->muted;
    char *av[] = { "pactl", "set-source-mute", d->pw_name, d->muted ? "1" : "0", NULL };
    util_spawn_bg(av);
}

void audio_select_src(AudioCfgState *as, int arr_idx) {
    if (!as || arr_idx < 0 || arr_idx >= as->n_sources) return;
    AudioDev *d = &as->sources[arr_idx];
    char jv[192];
    snprintf(jv, sizeof(jv), "{\"name\":\"%s\"}", d->pw_name);
    char *av[] = { "pw-metadata", "-n", "default", "0", "default.audio.source", jv, "Spa:String:JSON", NULL };
    util_spawn_bg(av);
    as->cur_src_idx = arr_idx;
    for (int i = 0; i < as->n_sources; i++) as->sources[i].is_active = (i == arr_idx);
}

void audio_pin_default_src(AudioCfgState *as, int arr_idx) {
    if (!as || arr_idx < 0 || arr_idx >= as->n_sources) return;
    AudioDev *d = &as->sources[arr_idx];
    char jv[192];
    snprintf(jv, sizeof(jv), "{\"name\":\"%s\"}", d->pw_name);
    char *av[] = { "pw-metadata", "-n", "default", "0", "default.configured.audio.source", jv, "Spa:String:JSON", NULL };
    util_spawn_bg(av);
    for (int i = 0; i < as->n_sources; i++) as->sources[i].is_saved_default = (i == arr_idx);
}

void audio_set_card_profile(AudioCfgState *as, int card_idx, int prof_idx) {
    if (!as || card_idx < 0 || card_idx >= as->n_cards) return;
    AudioCardInfo *c = &as->cards[card_idx];
    if (prof_idx < 0 || prof_idx >= c->n_profs) return;
    char *av[] = { "pactl", "set-card-profile", c->name, c->prof_names[prof_idx], NULL };
    util_run_wait_rc(av);
    audio_cfg_refresh(as);
}

void audio_set_stream_vol(AudioCfgState *as, int stream_idx, int vol_pct) {
    if (!as || stream_idx < 0 || stream_idx >= as->n_streams) return;
    if (vol_pct < 0) vol_pct = 0;
    if (vol_pct > 150) vol_pct = 150;
    AudioAppStream *st = &as->streams[stream_idx];
    if (st->vol_pct == vol_pct) return;
    st->vol_pct = vol_pct;
    char id[16], v[16];
    snprintf(id, sizeof(id), "%d", st->input_idx);
    snprintf(v, sizeof(v), "%d%%", vol_pct);
    char *av[] = { "pactl", "set-sink-input-volume", id, v, NULL };
    util_spawn_bg(av);
}

void audio_set_stream_route(AudioCfgState *as, int stream_idx, int sink_arr_idx) {
    if (!as || stream_idx < 0 || stream_idx >= as->n_streams) return;
    AudioAppStream *st = &as->streams[stream_idx];
    char key[96], nid[16];
    snprintf(key, sizeof(key), "app.route.%s", st->app_key);
    snprintf(nid, sizeof(nid), "%d", st->node_id);

    if (sink_arr_idx < 0) {
        char *c0[] = { "pw-metadata", "-n", "default", "-d", "0", key, NULL };
        util_run_wait_rc(c0);
        if (st->node_id >= 0) {
            char *c1[] = { "pw-metadata", "-n", "default", "-d", nid, "target.object", NULL };
            char *c2[] = { "pw-metadata", "-n", "default", "-d", nid, "target.node", NULL };
            util_run_wait_rc(c1);
            util_run_wait_rc(c2);
        }
        st->pinned = false;
    } else if (sink_arr_idx < as->n_sinks) {
        AudioDev *snk = &as->sinks[sink_arr_idx];
        char *c0[] = { "pw-metadata", "-n", "default", "0", key, snk->pw_name, "Spa:String", NULL };
        util_run_wait_rc(c0);
        if (st->node_id >= 0) {
            char *c1[] = { "pw-metadata", "-n", "default", "-d", nid, "target.node", NULL };
            char *c2[] = { "pw-metadata", "-n", "default", nid, "target.object", snk->pw_name, "Spa:String", NULL };
            util_run_wait_rc(c1);
            util_run_wait_rc(c2);
        }
        st->pinned = true;
        st->sink_idx = snk->idx;
    }
    audio_cfg_refresh(as);
}

void audio_clear_saved_route(AudioCfgState *as, int route_idx) {
    if (!as || route_idx < 0 || route_idx >= as->n_saved_routes) return;
    char key[96];
    snprintf(key, sizeof(key), "app.route.%s", as->saved_routes[route_idx].app_key);
    char *av[] = { "pw-metadata", "-n", "default", "-d", "0", key, NULL };
    util_run_wait_rc(av);
    audio_cfg_refresh(as);
}
