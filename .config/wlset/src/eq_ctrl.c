#define _GNU_SOURCE
#include "eq_ctrl.h"
#include "util.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../pipewire/pweq_core.h"
#pragma GCC diagnostic pop

struct EqCtrl {
    bool ready;
    PwClient pw;
    char conf_path[512];
    char presets_dir[512];

    EqProfile profiles[MAX_PROFILES];
    int nprof;
    int cur;

    HwSink addable[MAX_SINKS];
    int n_addable;

    char presets[MAX_PRESETS][128];
    int n_presets;

    EqState undo[UNDO_MAX];
    int n_undo;
    bool ab_active;
    EqState ab_saved;

    uint32_t dirty_mask;
    int64_t last_push_ms;
    bool need_save;
    bool drag_undo_pushed;
};

static EqProfile *cur_p(EqCtrl *ec) {
    if (!ec || ec->nprof <= 0) return NULL;
    if (ec->cur < 0) ec->cur = 0;
    if (ec->cur >= ec->nprof) ec->cur = ec->nprof - 1;
    return &ec->profiles[ec->cur];
}

static void push_undo(EqCtrl *ec) {
    EqProfile *p = cur_p(ec);
    if (!p) return;
    if (ec->n_undo >= UNDO_MAX) {
        memmove(&ec->undo[0], &ec->undo[1], (UNDO_MAX - 1) * sizeof(EqState));
        ec->n_undo = UNDO_MAX - 1;
    }
    ec->undo[ec->n_undo++] = p->st;
}

static void cancel_ab(EqCtrl *ec) {
    if (!ec->ab_active) return;
    EqProfile *p = cur_p(ec);
    if (p) p->st = ec->ab_saved;
    ec->ab_active = false;
}

static void flush_pw(EqCtrl *ec, bool force) {
    EqProfile *p = cur_p(ec);
    if (!p || ec->dirty_mask == 0) return;
    int64_t now = now_ms();
    if (!force && (now - ec->last_push_ms) < 40) return;
    pw_client_push_controls(&ec->pw, p->node_name, &p->st, ec->dirty_mask, false);
    ec->dirty_mask = 0;
    ec->last_push_ms = now;
}

static void persist_conf(EqCtrl *ec) {
    if (!ec->need_save || ec->nprof <= 0) return;
    if (getenv("WLSET_NO_RELOAD")) { ec->need_save = false; return; }
    save_conf_profiles(ec->conf_path, ec->profiles, ec->nprof);
    for (int i = 0; i < ec->nprof; i++) {
        ec->profiles[i].saved_st = ec->profiles[i].st;
        ec->profiles[i].dirty_save = false;
    }
    ec->need_save = false;
}

static void rebuild_addable(EqCtrl *ec) {
    ec->n_addable = 0;
    HwSink sinks[MAX_SINKS];
    int ns = pw_client_copy_sinks(&ec->pw, sinks, MAX_SINKS);
    for (int i = 0; i < ns && ec->n_addable < MAX_SINKS; i++) {
        bool exists = false;
        for (int j = 0; j < ec->nprof; j++) {
            if (!profile_is_global(&ec->profiles[j]) && profile_matches_sink(&ec->profiles[j], &sinks[i])) {
                exists = true;
                break;
            }
        }
        if (!exists) ec->addable[ec->n_addable++] = sinks[i];
    }
}

static void scan_presets(EqCtrl *ec) {
    ec->n_presets = 0;
    snprintf(ec->presets[ec->n_presets++], 128, "Flat");
    DIR *d = opendir(ec->presets_dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && ec->n_presets < MAX_PRESETS) {
        if (e->d_name[0] == '.') continue;
        size_t l = strlen(e->d_name);
        if (l > 4 && strcmp(e->d_name + l - 4, ".txt") == 0) {
            char name[128];
            snprintf(name, sizeof(name), "%.*s", (int)(l - 4), e->d_name);
            if (strcasecmp(name, "flat") == 0) continue;
            snprintf(ec->presets[ec->n_presets++], 128, "%s", name);
        }
    }
    closedir(d);
}

EqCtrl *eq_ctrl_create(void) {
    return calloc(1, sizeof(EqCtrl));
}

void eq_ctrl_destroy(EqCtrl *ec) {
    if (!ec) return;
    if (ec->ready) {
        if (ec->ab_active) {
            cancel_ab(ec);
            ec->dirty_mask = ((1u << (NUM_BANDS + 1)) - 1u);
            flush_pw(ec, true);
        } else {
            flush_pw(ec, true);
        }
        persist_conf(ec);
        pw_client_disconnect(&ec->pw);
    }
    free(ec);
}

void eq_ctrl_ensure_ready(EqCtrl *ec) {
    if (!ec || ec->ready) return;
    get_conf_path(ec->conf_path, sizeof(ec->conf_path));
    get_presets_dir(ec->presets_dir, sizeof(ec->presets_dir));
    ec->nprof = load_conf_profiles(ec->conf_path, ec->profiles, MAX_PROFILES);
    if (pw_client_connect(&ec->pw)) {
        sync_profiles_with_live(ec->profiles, &ec->nprof, &ec->pw);
    }
    if (ec->nprof == 0) {
        EqProfile *p = &ec->profiles[ec->nprof++];
        memset(p, 0, sizeof(*p));
        snprintf(p->label, sizeof(p->label), "Global");
        profile_finalize_identity(p);
        init_flat_state(&p->st);
        p->saved_st = p->st;
    }
    ec->cur = find_profile_for_active_sink(ec->profiles, ec->nprof, &ec->pw);
    rebuild_addable(ec);
    scan_presets(ec);
    ec->ready = true;
}

void eq_ctrl_refresh(EqCtrl *ec) {
    if (!ec) return;
    if (!ec->ready) { eq_ctrl_ensure_ready(ec); return; }
    if (!ec->ab_active && ec->dirty_mask == 0 && !ec->need_save) {
        sync_profiles_with_live(ec->profiles, &ec->nprof, &ec->pw);
    }
    rebuild_addable(ec);
    scan_presets(ec);
}

bool eq_ctrl_is_ready(const EqCtrl *ec) { return ec && ec->ready; }
int  eq_ctrl_prof_count(const EqCtrl *ec) { return ec ? ec->nprof : 0; }
int  eq_ctrl_cur_idx(const EqCtrl *ec) { return ec ? ec->cur : 0; }

void eq_ctrl_select_prof(EqCtrl *ec, int idx) {
    if (!ec || idx < 0 || idx >= ec->nprof || idx == ec->cur) return;
    if (ec->ab_active) {
        cancel_ab(ec);
        ec->dirty_mask = ((1u << (NUM_BANDS + 1)) - 1u);
        flush_pw(ec, true);
    } else {
        flush_pw(ec, true);
    }
    persist_conf(ec);
    ec->cur = idx;
    ec->n_undo = 0;
}

bool eq_ctrl_get_view(const EqCtrl *ec, int idx, EqProfView *out) {
    if (!ec || !out || idx < 0 || idx >= ec->nprof) return false;
    const EqProfile *p = &ec->profiles[idx];
    memset(out, 0, sizeof(*out));
    snprintf(out->label, sizeof(out->label), "%.95s", p->label);
    snprintf(out->node_name, sizeof(out->node_name), "%.127s", p->node_name);
    out->bypassed = p->st.bypassed;
    out->preamp_db = p->st.preamp_db;
    out->online = pw_client_node_online((PwClient *)&ec->pw, p->node_name);
    HwSink active;
    if (pw_client_get_active_sink((PwClient *)&ec->pw, &active)) {
        out->is_active_sink = profile_matches_sink(p, &active);
    }
    for (int i = 0; i < NUM_BANDS; i++) {
        out->freqs[i] = p->st.bands[i].freq;
        out->qs[i]    = p->st.bands[i].q;
        out->gains[i] = p->st.bands[i].gain;
    }
    return true;
}

int eq_ctrl_addable_sink_count(const EqCtrl *ec) { return ec ? ec->n_addable : 0; }

const char *eq_ctrl_addable_sink_label(const EqCtrl *ec, int add_idx) {
    if (!ec || add_idx < 0 || add_idx >= ec->n_addable) return "";
    const HwSink *sk = &ec->addable[add_idx];
    return sk->nick[0] ? sk->nick : (sk->description[0] ? sk->description : sk->node_name);
}

void eq_ctrl_add_profile_for_sink(EqCtrl *ec, int add_idx) {
    if (!ec || add_idx < 0 || add_idx >= ec->n_addable || ec->nprof >= MAX_PROFILES) return;
    HwSink sk = ec->addable[add_idx];
    EqProfile *np = &ec->profiles[ec->nprof];
    memset(np, 0, sizeof(*np));
    const char *lbl = sk.nick[0] ? sk.nick : (sk.description[0] ? sk.description : sk.node_name);
    snprintf(np->label, sizeof(np->label), "%.95s", lbl);
    make_slug(lbl, np->slug, sizeof(np->slug));
    if (!np->slug[0]) snprintf(np->slug, sizeof(np->slug), "dev%d", ec->nprof);
    if (sk.bluez_addr[0]) {
        snprintf(np->match_key, sizeof(np->match_key), "api.bluez5.address");
        snprintf(np->match_val, sizeof(np->match_val), "%.191s", sk.bluez_addr);
    } else {
        snprintf(np->match_key, sizeof(np->match_key), "node.name");
        snprintf(np->match_val, sizeof(np->match_val), "%.191s", sk.node_name);
    }
    profile_finalize_identity(np);
    init_flat_state(&np->st);
    np->saved_st = np->st;
    ec->cur = ec->nprof++;
    ec->n_undo = 0;
    ec->need_save = true;
    persist_conf(ec);
    rebuild_addable(ec);
    if (!getenv("WLSET_NO_RELOAD")) {
        char *av[] = { "systemctl", "--user", "restart", "pipewire", NULL };
        util_spawn_bg(av);
    }
}

int eq_ctrl_preset_count(const EqCtrl *ec) { return ec ? ec->n_presets : 0; }
const char *eq_ctrl_preset_name(const EqCtrl *ec, int idx) {
    if (!ec || idx < 0 || idx >= ec->n_presets) return "";
    return ec->presets[idx];
}

void eq_ctrl_apply_preset(EqCtrl *ec, int idx) {
    if (!ec || idx < 0 || idx >= ec->n_presets) return;
    if (idx == 0) { eq_ctrl_reset_flat(ec); return; }
    EqProfile *p = cur_p(ec);
    if (!p) return;
    char path[768];
    snprintf(path, sizeof(path), "%.511s/%.127s.txt", ec->presets_dir, ec->presets[idx]);
    cancel_ab(ec);
    push_undo(ec);
    if (load_apo_preset(path, &p->st)) {
        p->dirty_save = true;
        ec->need_save = true;
        ec->dirty_mask = ((1u << (NUM_BANDS + 1)) - 1u);
        flush_pw(ec, true);
        persist_conf(ec);
    }
}

void eq_ctrl_begin_drag(EqCtrl *ec) {
    if (!ec) return;
    cancel_ab(ec);
    ec->drag_undo_pushed = false;
}

void eq_ctrl_set_band_gain(EqCtrl *ec, int band, float gain_db, bool commit) {
    EqProfile *p = cur_p(ec);
    if (!p || band < 0 || band >= NUM_BANDS) return;
    float g = clampf(snap_half(gain_db), GAIN_MIN, GAIN_MAX);
    if (!ec->drag_undo_pushed) { push_undo(ec); ec->drag_undo_pushed = true; }
    if (fabsf(p->st.bands[band].gain - g) > 0.01f) {
        p->st.bands[band].gain = g;
        p->dirty_save = true;
        ec->need_save = true;
        ec->dirty_mask |= (1u << band);
    }
    flush_pw(ec, commit);
    if (commit) persist_conf(ec);
}

void eq_ctrl_nudge_band(EqCtrl *ec, int band, float delta_db) {
    EqProfile *p = cur_p(ec);
    if (!p || band < 0 || band >= NUM_BANDS) return;
    cancel_ab(ec);
    push_undo(ec);
    p->st.bands[band].gain = clampf(snap_half(p->st.bands[band].gain + delta_db), GAIN_MIN, GAIN_MAX);
    p->dirty_save = true;
    ec->need_save = true;
    ec->dirty_mask |= (1u << band);
    flush_pw(ec, true);
    persist_conf(ec);
}

void eq_ctrl_set_preamp(EqCtrl *ec, float db, bool commit) {
    EqProfile *p = cur_p(ec);
    if (!p) return;
    float g = clampf(snap_half(db), PREAMP_MIN, PREAMP_MAX);
    if (!ec->drag_undo_pushed) { push_undo(ec); ec->drag_undo_pushed = true; }
    if (fabsf(p->st.preamp_db - g) > 0.01f) {
        p->st.preamp_db = g;
        p->dirty_save = true;
        ec->need_save = true;
        ec->dirty_mask |= (1u << NUM_BANDS);
    }
    flush_pw(ec, commit);
    if (commit) persist_conf(ec);
}

void eq_ctrl_nudge_preamp(EqCtrl *ec, float delta_db) {
    EqProfile *p = cur_p(ec);
    if (!p) return;
    cancel_ab(ec);
    push_undo(ec);
    p->st.preamp_db = clampf(snap_half(p->st.preamp_db + delta_db), PREAMP_MIN, PREAMP_MAX);
    p->dirty_save = true;
    ec->need_save = true;
    ec->dirty_mask |= (1u << NUM_BANDS);
    flush_pw(ec, true);
    persist_conf(ec);
}

void eq_ctrl_end_drag(EqCtrl *ec) {
    if (!ec) return;
    ec->drag_undo_pushed = false;
    flush_pw(ec, true);
    persist_conf(ec);
}

void eq_ctrl_toggle_bypass(EqCtrl *ec) {
    EqProfile *p = cur_p(ec);
    if (!p) return;
    cancel_ab(ec);
    p->st.bypassed = !p->st.bypassed;
    p->dirty_save = true;
    ec->need_save = true;
    pw_client_set_bypass(&ec->pw, p->node_name, p->st.bypassed, true, false);
    persist_conf(ec);
}

void eq_ctrl_auto_preamp(EqCtrl *ec) {
    EqProfile *p = cur_p(ec);
    if (!p) return;
    cancel_ab(ec);
    push_undo(ec);
    float peak = compute_curve_peak_db(&p->st);
    float target = (peak > 0.05f) ? (-ceilf(peak * 10.0f) / 10.0f) : 0.0f;
    p->st.preamp_db = clampf(target, PREAMP_MIN, PREAMP_MAX);
    p->dirty_save = true;
    ec->need_save = true;
    ec->dirty_mask |= (1u << NUM_BANDS);
    flush_pw(ec, true);
    persist_conf(ec);
}

void eq_ctrl_reset_flat(EqCtrl *ec) {
    EqProfile *p = cur_p(ec);
    if (!p) return;
    cancel_ab(ec);
    push_undo(ec);
    bool byp = p->st.bypassed;
    init_flat_state(&p->st);
    p->st.bypassed = byp;
    p->dirty_save = true;
    ec->need_save = true;
    ec->dirty_mask = ((1u << (NUM_BANDS + 1)) - 1u);
    flush_pw(ec, true);
    persist_conf(ec);
}

void eq_ctrl_undo(EqCtrl *ec) {
    EqProfile *p = cur_p(ec);
    if (!p || ec->n_undo <= 0) return;
    cancel_ab(ec);
    bool old_byp = p->st.bypassed;
    p->st = ec->undo[--ec->n_undo];
    if (p->st.bypassed != old_byp) {
        pw_client_set_bypass(&ec->pw, p->node_name, p->st.bypassed, true, false);
    }
    p->dirty_save = true;
    ec->need_save = true;
    ec->dirty_mask = ((1u << (NUM_BANDS + 1)) - 1u);
    flush_pw(ec, true);
    persist_conf(ec);
}

bool eq_ctrl_can_undo(const EqCtrl *ec) { return ec && ec->n_undo > 0; }
bool eq_ctrl_is_ab(const EqCtrl *ec) { return ec && ec->ab_active; }

void eq_ctrl_toggle_ab(EqCtrl *ec) {
    EqProfile *p = cur_p(ec);
    if (!p) return;
    if (!ec->ab_active) {
        ec->ab_saved = p->st;
        float loud = 0.0f;
        compute_curve_metrics(&p->st, NULL, &loud);
        float comp_pre = clampf(p->st.preamp_db + loud, PREAMP_MIN, PREAMP_MAX);
        for (int i = 0; i < NUM_BANDS; i++) p->st.bands[i].gain = 0.0f;
        p->st.preamp_db = comp_pre;
        ec->ab_active = true;
    } else {
        p->st = ec->ab_saved;
        ec->ab_active = false;
    }
    ec->dirty_mask = ((1u << (NUM_BANDS + 1)) - 1u);
    flush_pw(ec, true);
}

void eq_ctrl_eval_curve(const EqCtrl *ec, int prof_idx, double *out_db, int n) {
    if (!ec || !out_db || n <= 1) return;
    for (int k = 0; k < n; k++) out_db[k] = 0.0;
    if (prof_idx < 0 || prof_idx >= ec->nprof) return;
    const EqState *st = &ec->profiles[prof_idx].st;

    const double fs = 48000.0;
    double b0[NUM_BANDS], b1[NUM_BANDS], b2[NUM_BANDS];
    double a0[NUM_BANDS], a1[NUM_BANDS], a2[NUM_BANDS];
    bool act[NUM_BANDS];

    for (int i = 0; i < NUM_BANDS; i++) {
        if (fabsf(st->bands[i].gain) < 0.01f) { act[i] = false; continue; }
        act[i] = true;
        double f0 = clampf(st->bands[i].freq, FREQ_MIN, (float)(fs * 0.49));
        double q  = clampf(st->bands[i].q, Q_MIN, Q_MAX);
        double A  = pow(10.0, (double)st->bands[i].gain / 40.0);
        double w0 = 2.0 * M_PI * f0 / fs;
        double cw = cos(w0), sw = sin(w0);
        double alpha = sw / (2.0 * q);
        b0[i] = 1.0 + alpha * A;  b1[i] = -2.0 * cw;  b2[i] = 1.0 - alpha * A;
        a0[i] = 1.0 + alpha / A;  a1[i] = -2.0 * cw;  a2[i] = 1.0 - alpha / A;
    }

    const double lmin = log(20.0), lmax = log(20000.0);
    for (int k = 0; k < n; k++) {
        double f = exp(lmin + (lmax - lmin) * ((double)k / (double)(n - 1)));
        double w = 2.0 * M_PI * f / fs;
        double c1 = cos(w), s1 = sin(w);
        double c2 = cos(2.0 * w), s2 = sin(2.0 * w);
        double sum = 0.0;
        for (int i = 0; i < NUM_BANDS; i++) {
            if (!act[i]) continue;
            double nr = b0[i] + b1[i] * c1 + b2[i] * c2;
            double ni = -(b1[i] * s1 + b2[i] * s2);
            double dr = a0[i] + a1[i] * c1 + a2[i] * c2;
            double di = -(a1[i] * s1 + a2[i] * s2);
            double num = nr * nr + ni * ni;
            double den = dr * dr + di * di;
            if (den > 1e-18 && num > 1e-18) sum += 10.0 * log10(num / den);
        }
        out_db[k] = sum;
    }
}
