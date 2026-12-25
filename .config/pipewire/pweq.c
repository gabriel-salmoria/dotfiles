/*
 * pweq — Zero-overhead PipeWire 20-Band Parametric EQ TUI & CLI
 *
 * Pure C + ncursesw + libpipewire-0.3 (0 background processes, ~0 MB idle RAM).
 * Talks directly to PipeWire filter-chain smart-filter nodes (`effect_input.pweq*`)
 * via native SPA Props pods and WirePlumber's `filters`/`default` metadata.
 *
 * Features:
 *   - Per-device WirePlumber smart filters (0% CPU when inactive, auto-routed)
 *   - Loudness-matched A/B compare (`x`) and silent undo stack (`u`)
 *   - 8-level sub-character bars, smart auto-zoom, ncspot-style mouse + hjkl
 *   - Exact RBJ biquad summed peak / headroom calculator + Auto-Preamp (`a`)
 *   - EqualizerAPO / AutoEQ `.txt` preset loader & saver
 *
 * Build:
 *   gcc -O2 -Wall -Wextra -o pweq pweq.c $(pkg-config --cflags --libs ncursesw libpipewire-0.3) -lm
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <locale.h>
#include <math.h>
#include <ncurses.h>
#include <pthread.h>
#include "pweq_core.h"

/* =========================================================================
 * TUI State, Layout, Undo, A/B & Hit-Testing
 * ========================================================================= */

enum {
    CP_DEFAULT = 1,
    CP_DIM,
    CP_BRIGHT,
    CP_GREEN,
    CP_YELLOW,
    CP_RED,
    CP_BTN,
    CP_BTN_ACTIVE,
    CP_BAR_SEL,
};

typedef struct {
    int y, x1, x2;
    int action;
} ClickRegion;

enum {
    ACT_BYPASS = 1,
    ACT_AB,
    ACT_AUTOPRE,
    ACT_FLAT,
    ACT_ZOOM,
    ACT_PRESETS,
    ACT_SAVE,
    ACT_DEVICES,
    ACT_EDIT_FREQ,
    ACT_EDIT_Q,
    ACT_ZERO,
};

typedef enum {
    MODE_NORMAL = 0,
    MODE_PRESETS,
    MODE_DEVICES,
    MODE_INPUT,
} UiMode;

typedef enum {
    INPUT_FREQ = 0,
    INPUT_Q,
    INPUT_GAIN,
    INPUT_SAVE_PRESET,
} InputKind;

typedef enum {
    AB_FLAT = 0,
    AB_SAVED,
} AbKind;

typedef struct {
    bool is_add;        /* false = existing profile, true = "+ Add: <sink>" */
    int profile_idx;    /* when !is_add */
    HwSink sink;        /* when is_add */
} DevMenuItem;

typedef struct {
    PwClient pw;
    char conf_path[512];
    char presets_dir[512];

    EqProfile profiles[MAX_PROFILES];
    int profile_count;
    int cur_prof;

    int sel;            /* -1 = Preamp, 0..19 = Band */
    float view_scale;   /* 6.0, 12.0, or 15.0 dB visual scale */
    uint32_t dirty_pw;  /* bitmask of controls pending push to PipeWire */
    int64_t last_push;
    bool dragging;

    /* A/B loudness-matched compare */
    bool ab_active;
    AbKind ab_kind;
    EqState ab_b_state;

    /* Silent undo ring buffer for current profile */
    EqState undo_stack[UNDO_MAX];
    int undo_count;
    int undo_last_col;
    int64_t undo_last_ms;

    UiMode mode;
    InputKind input_kind;
    char input_buf[64];
    int input_len;

    char preset_names[MAX_PRESETS][128];
    int preset_count;
    int preset_sel;

    DevMenuItem dev_items[MAX_PROFILES + MAX_SINKS];
    int dev_count;
    int dev_sel;

    char status_msg[128];
    int64_t status_until;

    /* Dynamic layout geometry for mouse hit-testing */
    int bar_top, bar_bot, bar_seam;
    int pre_x1, pre_x2;
    int band_x1[NUM_BANDS], band_x2[NUM_BANDS];
    ClickRegion regions[20];
    int region_count;

    int modal_y, modal_x, modal_h, modal_w;
} App;

static volatile sig_atomic_t g_quit = 0;

static void on_signal(int sig) {
    (void)sig;
    g_quit = 1;
}

static EqProfile *cur_profile(App *app) {
    if (app->cur_prof < 0 || app->cur_prof >= app->profile_count) app->cur_prof = 0;
    return &app->profiles[app->cur_prof];
}

static void set_status(App *app, const char *msg) {
    snprintf(app->status_msg, sizeof(app->status_msg), "%s", msg);
    app->status_until = now_ms() + 3000;
}

static void mark_dirty(App *app, int col) {
    EqProfile *p = cur_profile(app);
    if (col < 0) app->dirty_pw |= (1u << NUM_BANDS);
    else if (col < NUM_BANDS) app->dirty_pw |= (1u << col);
    p->dirty_save = !eq_states_equal(&p->st, &p->saved_st);
}

static void mark_all_dirty(App *app) {
    EqProfile *p = cur_profile(app);
    app->dirty_pw |= ((1u << (NUM_BANDS + 1)) - 1u);
    p->dirty_save = !eq_states_equal(&p->st, &p->saved_st);
}

static void maybe_push_pw(App *app, bool force) {
    if (!app->dirty_pw) return;
    if (app->ab_active) return;
    int64_t t = now_ms();
    if (!force && (t - app->last_push) < LIVE_THROTTLE_MS) return;
    EqProfile *p = cur_profile(app);
    if (pw_client_push_controls(&app->pw, p->node_name, &p->st, app->dirty_pw, force)) {
        app->dirty_pw = 0;
        app->last_push = t;
    }
}

static void exit_ab_mode(App *app, bool push_live) {
    if (!app->ab_active) return;
    app->ab_active = false;
    if (push_live) {
        EqProfile *p = cur_profile(app);
        uint32_t all = (1u << (NUM_BANDS + 1)) - 1u;
        pw_client_push_controls(&app->pw, p->node_name, &p->st, all, true);
        app->dirty_pw = 0;
    }
}

static void undo_clear(App *app) {
    app->undo_count = 0;
    app->undo_last_col = -99;
    app->undo_last_ms = 0;
}

static void undo_push(App *app, int coalesce_col) {
    int64_t t = now_ms();
    if (coalesce_col != -99 && coalesce_col == app->undo_last_col &&
        (t - app->undo_last_ms) < 600 && app->undo_count > 0) {
        app->undo_last_ms = t;
        return;
    }
    EqProfile *p = cur_profile(app);
    if (app->undo_count == UNDO_MAX) {
        memmove(&app->undo_stack[0], &app->undo_stack[1], (UNDO_MAX - 1) * sizeof(EqState));
        app->undo_count = UNDO_MAX - 1;
    }
    app->undo_stack[app->undo_count++] = p->st;
    app->undo_last_col = coalesce_col;
    app->undo_last_ms = t;
}

static void auto_pick_scale(App *app) {
    const EqState *st = app->ab_active ? &app->ab_b_state : &cur_profile(app)->st;
    float max_abs = 0.0f;
    for (int i = 0; i < NUM_BANDS; i++) {
        float a = fabsf(st->bands[i].gain);
        if (a > max_abs) max_abs = a;
    }
    if (max_abs <= 5.5f) app->view_scale = 6.0f;
    else if (max_abs <= 11.5f) app->view_scale = 12.0f;
    else app->view_scale = 15.0f;
}

static void ensure_scale_fits(App *app, float gain) {
    float a = fabsf(gain);
    if (a > app->view_scale) {
        if (a <= 12.0f) app->view_scale = 12.0f;
        else app->view_scale = 15.0f;
    }
}

static void do_undo(App *app) {
    exit_ab_mode(app, false);
    if (app->undo_count <= 0) {
        set_status(app, "Nothing to undo");
        return;
    }
    EqProfile *p = cur_profile(app);
    bool keep_bypass = p->st.bypassed;
    p->st = app->undo_stack[--app->undo_count];
    p->st.bypassed = keep_bypass;
    app->undo_last_col = -99;
    mark_all_dirty(app);
    maybe_push_pw(app, true);
    auto_pick_scale(app);
    set_status(app, "Undo");
}

static void do_toggle_ab(App *app) {
    EqProfile *p = cur_profile(app);
    if (app->ab_active) {
        exit_ab_mode(app, true);
        set_status(app, "A/B: back to active EQ (A)");
        return;
    }
    if (p->st.bypassed) {
        set_status(app, "Un-bypass EQ first to use A/B compare");
        return;
    }
    /* Ensure latest A tweaks are flushed first */
    maybe_push_pw(app, true);

    float loud_a = 0.0f;
    compute_curve_metrics(&p->st, NULL, &loud_a);

    if (p->dirty_save) {
        app->ab_kind = AB_SAVED;
        app->ab_b_state = p->saved_st;
        app->ab_b_state.bypassed = false;
    } else {
        app->ab_kind = AB_FLAT;
        app->ab_b_state = p->st;
        for (int i = 0; i < NUM_BANDS; i++) app->ab_b_state.bands[i].gain = 0.0f;
        /* Match perceived 80-8kHz loudness so Flat doesn't jump +10 dB louder */
        app->ab_b_state.preamp_db = clampf(snap_half(p->st.preamp_db + loud_a),
                                           PREAMP_MIN, PREAMP_MAX);
    }

    uint32_t all = (1u << (NUM_BANDS + 1)) - 1u;
    pw_client_push_controls(&app->pw, p->node_name, &app->ab_b_state, all, true);
    app->ab_active = true;

    char msg[96];
    if (app->ab_kind == AB_SAVED)
        snprintf(msg, sizeof(msg), "A/B: listening to last saved curve (press x to return)");
    else
        snprintf(msg, sizeof(msg), "A/B: loudness-matched Flat at %+.1f dB (press x to return)",
                 app->ab_b_state.preamp_db);
    set_status(app, msg);
}

static void do_toggle_bypass(App *app) {
    exit_ab_mode(app, true);
    EqProfile *p = cur_profile(app);
    p->st.bypassed = !p->st.bypassed;
    if (pw_client_set_bypass(&app->pw, p->node_name, p->st.bypassed, true, false)) {
        /* Keep local Global state synced if safeguard auto-disabled it */
        if (p->st.bypassed && !profile_is_global(p)) {
            for (int i = 0; i < app->profile_count; i++) {
                if (profile_is_global(&app->profiles[i]))
                    app->profiles[i].st.bypassed = true;
            }
        }
        set_status(app, p->st.bypassed ? "EQ bypassed (true hardware bypass)" : "EQ active");
    } else {
        set_status(app, "Profile node offline — save & restart pipewire");
    }
}

static void do_auto_preamp(App *app) {
    exit_ab_mode(app, false);
    undo_push(app, -99);
    EqProfile *p = cur_profile(app);
    float peak = compute_curve_peak_db(&p->st);
    float target = (peak > 0.0f) ? -ceilf(peak * 2.0f) * 0.5f : 0.0f;
    p->st.preamp_db = clampf(target, PREAMP_MIN, 0.0f);
    mark_dirty(app, -1);
    maybe_push_pw(app, true);
    char msg[96];
    snprintf(msg, sizeof(msg), "Auto-preamp set to %.1f dB (curve peak +%.1f dB)",
             p->st.preamp_db, peak);
    set_status(app, msg);
}

static void do_flatten(App *app) {
    exit_ab_mode(app, false);
    undo_push(app, -99);
    EqProfile *p = cur_profile(app);
    p->st.preamp_db = 0.0f;
    for (int i = 0; i < NUM_BANDS; i++) p->st.bands[i].gain = 0.0f;
    mark_all_dirty(app);
    maybe_push_pw(app, true);
    set_status(app, "Flattened all bands & preamp to 0.0 dB (press s to save)");
}

static void do_save(App *app) {
    exit_ab_mode(app, true);
    maybe_push_pw(app, true);
    if (save_conf_profiles(app->conf_path, app->profiles, app->profile_count)) {
        for (int i = 0; i < app->profile_count; i++) {
            app->profiles[i].saved_st = app->profiles[i].st;
            app->profiles[i].dirty_save = false;
        }
        set_status(app, "Saved all profiles to 10-eq.conf");
    } else {
        set_status(app, "Error: failed to write 10-eq.conf");
    }
}

static void do_cycle_zoom(App *app) {
    const EqState *st = app->ab_active ? &app->ab_b_state : &cur_profile(app)->st;
    float max_abs = 0.0f;
    for (int i = 0; i < NUM_BANDS; i++) {
        float a = fabsf(st->bands[i].gain);
        if (a > max_abs) max_abs = a;
    }
    if (app->view_scale < 9.0f) app->view_scale = 12.0f;
    else if (app->view_scale < 13.5f) app->view_scale = 15.0f;
    else app->view_scale = (max_abs <= 6.0f) ? 6.0f : (max_abs <= 12.0f ? 12.0f : 15.0f);
}

static void do_adjust_col(App *app, int col, float delta) {
    exit_ab_mode(app, false);
    undo_push(app, col);
    EqProfile *p = cur_profile(app);
    if (col < 0) {
        p->st.preamp_db = clampf(snap_half(p->st.preamp_db + delta), PREAMP_MIN, PREAMP_MAX);
        mark_dirty(app, -1);
    } else if (col < NUM_BANDS) {
        p->st.bands[col].gain = clampf(snap_half(p->st.bands[col].gain + delta), GAIN_MIN, GAIN_MAX);
        ensure_scale_fits(app, p->st.bands[col].gain);
        mark_dirty(app, col);
    }
}

static void do_set_col_from_y(App *app, int col, int y) {
    if (app->bar_bot <= app->bar_top) return;
    exit_ab_mode(app, false);
    EqProfile *p = cur_profile(app);
    int seam = app->bar_seam;
    if (col < 0) {
        float db;
        if (y <= seam - 1) {
            float pos_h = (float)((seam - 1) - app->bar_top);
            float frac = (pos_h > 0.0f) ? (float)((seam - 1) - y) / pos_h : 0.0f;
            db = clampf(frac, 0.0f, 1.0f) * PREAMP_MAX;
        } else {
            float neg_h = (float)(app->bar_bot - seam + 1);
            float frac = (neg_h > 0.0f) ? (float)(y - seam + 1) / neg_h : 0.0f;
            db = -clampf(frac, 0.0f, 1.0f) * (-PREAMP_MIN);
        }
        p->st.preamp_db = clampf(snap_half(db), PREAMP_MIN, PREAMP_MAX);
        mark_dirty(app, -1);
    } else if (col < NUM_BANDS) {
        float sc = app->view_scale;
        float db;
        if (y <= seam - 1) {
            float pos_h = (float)((seam - 1) - app->bar_top);
            float frac = (pos_h > 0.0f) ? (float)((seam - 1) - y) / pos_h : 0.0f;
            db = clampf(frac, 0.0f, 1.0f) * sc;
        } else {
            float neg_h = (float)(app->bar_bot - seam + 1);
            float frac = (neg_h > 0.0f) ? (float)(y - seam + 1) / neg_h : 0.0f;
            db = -clampf(frac, 0.0f, 1.0f) * sc;
        }
        p->st.bands[col].gain = clampf(snap_half(db), GAIN_MIN, GAIN_MAX);
        mark_dirty(app, col);
    }
}

/* =========================================================================
 * Presets & Per-Device Modal Actions
 * ========================================================================= */

static void scan_presets(App *app) {
    app->preset_count = 0;
    DIR *d = opendir(app->presets_dir);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) && app->preset_count < MAX_PRESETS) {
        size_t n = strlen(ent->d_name);
        if (n < 5 || strcmp(ent->d_name + n - 4, ".txt") != 0) continue;
        snprintf(app->preset_names[app->preset_count],
                 sizeof(app->preset_names[0]), "%.*s", (int)(n - 4), ent->d_name);
        app->preset_count++;
    }
    closedir(d);

    for (int i = 0; i < app->preset_count; i++) {
        for (int j = i + 1; j < app->preset_count; j++) {
            if (strcmp(app->preset_names[i], app->preset_names[j]) > 0) {
                char tmp[128];
                memcpy(tmp, app->preset_names[i], sizeof(tmp));
                memcpy(app->preset_names[i], app->preset_names[j], sizeof(tmp));
                memcpy(app->preset_names[j], tmp, sizeof(tmp));
            }
        }
    }
    if (app->preset_sel >= app->preset_count)
        app->preset_sel = app->preset_count > 0 ? app->preset_count - 1 : 0;
}

static void build_dev_menu(App *app) {
    app->dev_count = 0;
    for (int i = 0; i < app->profile_count; i++) {
        app->dev_items[app->dev_count++] = (DevMenuItem){ false, i, {0} };
    }

    HwSink sinks[MAX_SINKS];
    int ns = pw_client_copy_sinks(&app->pw, sinks, MAX_SINKS);
    for (int s = 0; s < ns; s++) {
        bool covered = false;
        for (int i = 0; i < app->profile_count; i++) {
            if (profile_matches_sink(&app->profiles[i], &sinks[s])) {
                covered = true;
                break;
            }
        }
        if (!covered && app->profile_count < MAX_PROFILES &&
            app->dev_count < (int)(sizeof(app->dev_items) / sizeof(app->dev_items[0]))) {
            app->dev_items[app->dev_count++] = (DevMenuItem){ true, -1, sinks[s] };
        }
    }
    if (app->dev_sel >= app->dev_count)
        app->dev_sel = app->dev_count > 0 ? app->dev_count - 1 : 0;
}

static bool reload_pipewire_service(App *app) {
    pw_client_disconnect(&app->pw);
    pid_t pid = fork();
    if (pid == 0) {
        FILE *null_f = fopen("/dev/null", "w");
        if (null_f) {
            dup2(fileno(null_f), STDOUT_FILENO);
            dup2(fileno(null_f), STDERR_FILENO);
            fclose(null_f);
        }
        execlp("systemctl", "systemctl", "--user", "restart", "pipewire", "wireplumber", (char *)NULL);
        _exit(127);
    }
    if (pid > 0) {
        int st = 0;
        waitpid(pid, &st, 0);
    }
    /* Wait briefly for PipeWire & WirePlumber to bind smart filters */
    for (int attempt = 0; attempt < 10; attempt++) {
        usleep(180000);
        if (pw_client_connect(&app->pw)) {
            sync_profiles_with_live(app->profiles, &app->profile_count, &app->pw);
            return true;
        }
        pw_client_disconnect(&app->pw);
    }
    return false;
}

static void switch_to_profile(App *app, int idx) {
    if (idx < 0 || idx >= app->profile_count) return;
    exit_ab_mode(app, true);
    maybe_push_pw(app, true);
    app->cur_prof = idx;
    undo_clear(app);
    auto_pick_scale(app);
}

static void add_profile_for_sink(App *app, const HwSink *s) {
    if (app->profile_count >= MAX_PROFILES) {
        set_status(app, "Maximum profile count reached");
        return;
    }
    exit_ab_mode(app, true);
    maybe_push_pw(app, true);

    EqProfile created;
    memset(&created, 0, sizeof(created));
    init_flat_state(&created.st);

    const char *nice = s->description[0] ? s->description : s->nick;
    snprintf(created.label, sizeof(created.label), "%.48s", nice);
    char base_slug[48];
    make_slug(created.label, base_slug, sizeof(base_slug));
    snprintf(created.slug, sizeof(created.slug), "%s", base_slug);
    /* Ensure unique slug */
    for (int suf = 2; suf < 32; suf++) {
        bool dup = false;
        for (int i = 0; i < app->profile_count; i++) {
            if (strcmp(app->profiles[i].slug, created.slug) == 0) { dup = true; break; }
        }
        if (!dup) break;
        snprintf(created.slug, sizeof(created.slug), "%s_%d", base_slug, suf);
    }
    snprintf(created.node_name, sizeof(created.node_name), "%s.%s", EQ_NODE_PREFIX, created.slug);

    if (s->bluez_addr[0]) {
        snprintf(created.match_key, sizeof(created.match_key), "api.bluez5.address");
        snprintf(created.match_val, sizeof(created.match_val), "%s", s->bluez_addr);
    } else {
        snprintf(created.match_key, sizeof(created.match_key), "node.name");
        snprintf(created.match_val, sizeof(created.match_val), "%s", s->node_name);
    }
    created.saved_st = created.st;
    created.dirty_save = false;

    /* Put targeted profiles before Global fallback */
    int insert_at = app->profile_count;
    for (int i = 0; i < app->profile_count; i++) {
        if (profile_is_global(&app->profiles[i])) {
            insert_at = i;
            break;
        }
    }
    if (insert_at < app->profile_count) {
        memmove(&app->profiles[insert_at + 1], &app->profiles[insert_at],
                (size_t)(app->profile_count - insert_at) * sizeof(EqProfile));
    }
    app->profiles[insert_at] = created;
    app->profile_count++;

    if (save_conf_profiles(app->conf_path, app->profiles, app->profile_count)) {
        for (int i = 0; i < app->profile_count; i++) {
            app->profiles[i].saved_st = app->profiles[i].st;
            app->profiles[i].dirty_save = false;
        }
        app->cur_prof = insert_at;
        undo_clear(app);
        auto_pick_scale(app);
        app->mode = MODE_NORMAL;
        if (reload_pipewire_service(app)) {
            char msg[128];
            snprintf(msg, sizeof(msg), "Added '%.64s' and reloaded PipeWire", created.label);
            set_status(app, msg);
        } else {
            set_status(app, "Profile saved — restart pipewire manually to activate");
        }
    } else {
        set_status(app, "Error writing 10-eq.conf");
    }
}

static void remove_selected_device_profile(App *app) {
    if (app->dev_count <= 0 || app->dev_sel < 0 || app->dev_sel >= app->dev_count) return;
    DevMenuItem *it = &app->dev_items[app->dev_sel];
    if (it->is_add) return;
    int idx = it->profile_idx;
    if (idx < 0 || idx >= app->profile_count) return;
    if (profile_is_global(&app->profiles[idx]) || app->profile_count <= 1) {
        set_status(app, "Cannot remove Global fallback profile");
        return;
    }

    char removed_lbl[96];
    snprintf(removed_lbl, sizeof(removed_lbl), "%s", app->profiles[idx].label);
    exit_ab_mode(app, false);
    memmove(&app->profiles[idx], &app->profiles[idx + 1],
            (size_t)(app->profile_count - idx - 1) * sizeof(EqProfile));
    app->profile_count--;
    if (app->cur_prof >= app->profile_count) app->cur_prof = app->profile_count - 1;
    undo_clear(app);

    if (save_conf_profiles(app->conf_path, app->profiles, app->profile_count)) {
        app->mode = MODE_NORMAL;
        reload_pipewire_service(app);
        app->cur_prof = find_profile_for_active_sink(app->profiles, app->profile_count, &app->pw);
        auto_pick_scale(app);
        char msg[128];
        snprintf(msg, sizeof(msg), "Removed '%.64s' and reloaded PipeWire", removed_lbl);
        set_status(app, msg);
    }
}

static void start_input(App *app, InputKind kind) {
    exit_ab_mode(app, true);
    EqProfile *p = cur_profile(app);
    app->mode = MODE_INPUT;
    app->input_kind = kind;
    app->input_buf[0] = '\0';
    app->input_len = 0;
    if (kind == INPUT_FREQ && app->sel >= 0) {
        snprintf(app->input_buf, sizeof(app->input_buf), "%.1f", p->st.bands[app->sel].freq);
    } else if (kind == INPUT_Q && app->sel >= 0) {
        snprintf(app->input_buf, sizeof(app->input_buf), "%.2f", p->st.bands[app->sel].q);
    } else if (kind == INPUT_GAIN) {
        float g = (app->sel < 0) ? p->st.preamp_db : p->st.bands[app->sel].gain;
        snprintf(app->input_buf, sizeof(app->input_buf), "%.1f", g);
    }
    app->input_len = (int)strlen(app->input_buf);
}

static void commit_input(App *app) {
    EqProfile *p = cur_profile(app);
    if (app->input_kind == INPUT_SAVE_PRESET) {
        if (app->input_len > 0) {
            char clean[64];
            int k = 0;
            for (int i = 0; i < app->input_len && k < 60; i++) {
                unsigned char c = (unsigned char)app->input_buf[i];
                if (isalnum(c) || c == '-' || c == '_') clean[k++] = (char)c;
                else if (c == ' ') clean[k++] = '-';
            }
            clean[k] = '\0';
            if (k > 0) {
                char path[640];
                snprintf(path, sizeof(path), "%s/%s.txt", app->presets_dir, clean);
                if (save_apo_preset(path, &p->st)) {
                    scan_presets(app);
                    char msg[128];
                    snprintf(msg, sizeof(msg), "Saved preset '%s'", clean);
                    set_status(app, msg);
                } else {
                    set_status(app, "Error saving preset");
                }
            }
        }
    } else if (app->input_len > 0) {
        char *end = NULL;
        float v = strtof(app->input_buf, &end);
        if (end && end != app->input_buf) {
            undo_push(app, -99);
            if (app->input_kind == INPUT_FREQ && app->sel >= 0) {
                p->st.bands[app->sel].freq = clampf(v, FREQ_MIN, FREQ_MAX);
                mark_dirty(app, app->sel);
                maybe_push_pw(app, true);
            } else if (app->input_kind == INPUT_Q && app->sel >= 0) {
                p->st.bands[app->sel].q = clampf(v, Q_MIN, Q_MAX);
                mark_dirty(app, app->sel);
                maybe_push_pw(app, true);
            } else if (app->input_kind == INPUT_GAIN) {
                if (app->sel < 0) {
                    p->st.preamp_db = clampf(v, PREAMP_MIN, PREAMP_MAX);
                    mark_dirty(app, -1);
                } else {
                    p->st.bands[app->sel].gain = clampf(v, GAIN_MIN, GAIN_MAX);
                    ensure_scale_fits(app, p->st.bands[app->sel].gain);
                    mark_dirty(app, app->sel);
                }
                maybe_push_pw(app, true);
            }
        }
    }
    app->mode = MODE_NORMAL;
}

static void load_selected_preset(App *app) {
    if (app->preset_count <= 0 || app->preset_sel < 0 || app->preset_sel >= app->preset_count) return;
    exit_ab_mode(app, false);
    undo_push(app, -99);
    EqProfile *p = cur_profile(app);
    char path[640];
    snprintf(path, sizeof(path), "%s/%s.txt", app->presets_dir, app->preset_names[app->preset_sel]);
    if (load_apo_preset(path, &p->st)) {
        auto_pick_scale(app);
        mark_all_dirty(app);
        maybe_push_pw(app, true);
        char msg[128];
        snprintf(msg, sizeof(msg), "Loaded '%s' onto %s (press s to save)",
                 app->preset_names[app->preset_sel], p->label);
        set_status(app, msg);
    } else {
        set_status(app, "Failed to parse preset file");
    }
    app->mode = MODE_NORMAL;
}

/* =========================================================================
 * Drawing (ncursesw — monochrome dark, 8-level bars, zero-bloat header)
 * ========================================================================= */

static void add_region(App *app, int y, int x1, int x2, int action) {
    if (app->region_count < (int)(sizeof(app->regions) / sizeof(app->regions[0]))) {
        app->regions[app->region_count++] = (ClickRegion){ y, x1, x2, action };
    }
}

static void draw_hline_utf8(int y, int x1, int x2) {
    move(y, x1);
    for (int x = x1; x <= x2; x++) addstr("─");
}

static void draw_box_utf8(int y, int x, int h, int w) {
    if (h < 2 || w < 2) return;
    mvaddstr(y, x, "┌");
    draw_hline_utf8(y, x + 1, x + w - 2);
    mvaddstr(y, x + w - 1, "┐");
    for (int r = y + 1; r < y + h - 1; r++) {
        mvaddstr(r, x, "│");
        mvaddstr(r, x + w - 1, "│");
    }
    mvaddstr(y + h - 1, x, "└");
    draw_hline_utf8(y + h - 1, x + 1, x + w - 2);
    mvaddstr(y + h - 1, x + w - 1, "┘");
}

static void format_freq_short(float f, char *buf, size_t len) {
    if (f >= 10000.0f) snprintf(buf, len, "%2.0fk", f / 1000.0f);
    else if (f >= 1000.0f) snprintf(buf, len, "%.1fk", f / 1000.0f);
    else snprintf(buf, len, "%.0f", f);
}

static void draw_vertical_slider(int top, int bot, int seam, int x, int w,
                                 float val, float vmin, float vmax,
                                 bool selected, bool dimmed) {
    static const char *UP_BLK[9] = { " ", "▁", "▂", "▃", "▄", "▅", "▆", "▇", "█" };
    static const char *DN_INV[9] = { " ", "▇", "▆", "▅", "▄", "▃", "▂", "▁", "█" };

    if (bot - top + 1 < 3 || w < 1) return;

    int bar_w = (w >= 4) ? 2 : 1;
    int bx = x + (w - bar_w) / 2;

    int bar_pair = dimmed ? CP_DIM : (selected ? CP_BAR_SEL : CP_DEFAULT);
    attr_t bar_attr = COLOR_PAIR(bar_pair);

    if (selected) {
        attron(COLOR_PAIR(CP_DIM));
        for (int r = top; r <= bot; r++) mvaddstr(r, bx, "┆");
        attroff(COLOR_PAIR(CP_DIM));
    }

    if (seam - 1 >= top && seam - 1 <= bot) {
        attron(COLOR_PAIR(CP_DIM));
        for (int c = x; c < x + w; c++) mvaddstr(seam - 1, c, "▁");
        attroff(COLOR_PAIR(CP_DIM));
    }

    if (fabsf(val) < 0.05f) {
        if (seam - 1 >= top && seam - 1 <= bot) {
            attron(bar_attr);
            for (int c = 0; c < bar_w; c++) mvaddstr(seam - 1, bx + c, "▁");
            attroff(bar_attr);
        }
        return;
    }

    if (val > 0.0f) {
        int pos_rows = seam - top;
        if (pos_rows <= 0) return;
        int eights = (int)roundf((clampf(val, 0.0f, vmax) / vmax) * (float)(pos_rows * 8));
        if (eights < 1) eights = 1;
        if (eights > pos_rows * 8) eights = pos_rows * 8;
        int full = eights / 8;
        int rem = eights % 8;

        attron(bar_attr);
        for (int k = 0; k < full; k++) {
            int r = seam - 1 - k;
            for (int c = 0; c < bar_w; c++) mvaddstr(r, bx + c, "█");
        }
        if (rem > 0 && (seam - 1 - full) >= top) {
            int r = seam - 1 - full;
            for (int c = 0; c < bar_w; c++) mvaddstr(r, bx + c, UP_BLK[rem]);
        }
        attroff(bar_attr);
    } else {
        int neg_rows = bot - seam + 1;
        if (neg_rows <= 0) return;
        int eights = (int)roundf((clampf(-val, 0.0f, -vmin) / (-vmin)) * (float)(neg_rows * 8));
        if (eights < 1) eights = 1;
        if (eights > neg_rows * 8) eights = neg_rows * 8;
        int full = eights / 8;
        int rem = eights % 8;

        for (int k = 0; k < full; k++) {
            int r = seam + k;
            attron(bar_attr);
            for (int c = 0; c < bar_w; c++) mvaddstr(r, bx + c, "█");
            attroff(bar_attr);
        }
        if (rem > 0 && (seam + full) <= bot) {
            int r = seam + full;
            attron(bar_attr | A_REVERSE);
            for (int c = 0; c < bar_w; c++) mvaddstr(r, bx + c, DN_INV[rem]);
            attroff(bar_attr | A_REVERSE);
        }
    }
}

static void render(App *app) {
    int rows, cols;
    getmaxyx(stdscr, rows, cols);
    erase();
    app->region_count = 0;

    if (rows < 15 || cols < 64) {
        mvprintw(rows / 2, 2, "Terminal too small (%dx%d). Need at least 64x15.", cols, rows);
        refresh();
        return;
    }

    EqProfile *prof = cur_profile(app);
    const EqState *disp = app->ab_active ? &app->ab_b_state : &prof->st;
    bool bars_dim = disp->bypassed || app->ab_active;

    /* Outer frame */
    attron(COLOR_PAIR(CP_DIM));
    draw_box_utf8(0, 0, rows, cols);
    attroff(COLOR_PAIR(CP_DIM));

    /* Title + clickable [▸ Device] pill in top border */
    attron(COLOR_PAIR(CP_BRIGHT) | A_BOLD);
    mvaddstr(0, 2, " pweq ");
    attroff(COLOR_PAIR(CP_BRIGHT) | A_BOLD);

    attron(COLOR_PAIR(CP_DIM));
    addstr("· ");
    attroff(COLOR_PAIR(CP_DIM));

    int dev_pill_x = 10;
    char dev_pill[48];
    snprintf(dev_pill, sizeof(dev_pill), "[▸ %.24s]", prof->label);
    int dev_pill_w = utf8_cols(dev_pill);
    attron(COLOR_PAIR(CP_DEFAULT) | A_BOLD);
    mvaddstr(0, dev_pill_x, dev_pill);
    attroff(COLOR_PAIR(CP_DEFAULT) | A_BOLD);
    addstr(" ");
    add_region(app, 0, dev_pill_x, dev_pill_x + dev_pill_w - 1, ACT_DEVICES);

    /* PipeWire live status on top-right border */
    bool pw_ok = pw_client_node_online(&app->pw, prof->node_name);
    const char *conn_txt = pw_ok ? " PipeWire: LIVE " : " PipeWire: OFFLINE ";
    attron(COLOR_PAIR(pw_ok ? CP_GREEN : CP_RED));
    mvaddstr(0, cols - (int)strlen(conn_txt) - 2, conn_txt);
    attroff(COLOR_PAIR(pw_ok ? CP_GREEN : CP_RED));

    /* Row 1: Status badge + Headroom bar */
    float curve_peak = compute_curve_peak_db(disp);
    float net_peak = disp->preamp_db + curve_peak;

    int x = 2;
    const char *badge;
    int badge_w;
    int badge_cp;
    int badge_act;
    if (app->ab_active) {
        badge = (app->ab_kind == AB_SAVED) ? " ◐ A/B: SAVED " : " ◐ A/B: FLAT ";
        badge_w = (app->ab_kind == AB_SAVED) ? 14 : 13;
        badge_cp = CP_YELLOW;
        badge_act = ACT_AB;
    } else if (prof->st.bypassed) {
        badge = " ○ BYPASSED ";
        badge_w = 12;
        badge_cp = CP_YELLOW;
        badge_act = ACT_BYPASS;
    } else {
        badge = " ● ACTIVE ";
        badge_w = 10;
        badge_cp = CP_GREEN;
        badge_act = ACT_BYPASS;
    }
    attron(COLOR_PAIR(badge_cp) | A_BOLD | A_REVERSE);
    mvaddstr(1, x, badge);
    attroff(COLOR_PAIR(badge_cp) | A_BOLD | A_REVERSE);
    add_region(app, 1, x, x + badge_w - 1, badge_act);
    x += badge_w + 2;

    attron(COLOR_PAIR(CP_DEFAULT));
    mvprintw(1, x, "Preamp: %+.1f dB", disp->preamp_db);
    x += 18;
    mvprintw(1, x, "Peak: %+.1f dB", curve_peak);
    x += 16;
    attroff(COLOR_PAIR(CP_DEFAULT));

    int net_cp = (net_peak > 0.05f) ? CP_RED : (net_peak > -1.0f ? CP_YELLOW : CP_GREEN);
    attron(COLOR_PAIR(net_cp) | (net_peak > 0.05f ? A_BOLD : 0));
    if (net_peak > 0.05f)
        mvprintw(1, x, "CLIP %+.1f dB!", net_peak);
    else
        mvprintw(1, x, "Headroom: %+.1f dB", net_peak);
    attroff(COLOR_PAIR(net_cp) | (net_peak > 0.05f ? A_BOLD : 0));

    bool any_unsaved = false;
    for (int i = 0; i < app->profile_count; i++) {
        if (app->profiles[i].dirty_save) { any_unsaved = true; break; }
    }
    if (any_unsaved && cols >= 82) {
        attron(COLOR_PAIR(CP_YELLOW));
        mvaddstr(1, cols - 11, "*unsaved");
        attroff(COLOR_PAIR(CP_YELLOW));
    }

    /* Divider row 2 */
    attron(COLOR_PAIR(CP_DIM));
    mvaddstr(2, 0, "├");
    draw_hline_utf8(2, 1, cols - 2);
    mvaddstr(2, cols - 1, "┤");
    attroff(COLOR_PAIR(CP_DIM));

    /* Bottom divider */
    int div_bot = rows - 4;
    attron(COLOR_PAIR(CP_DIM));
    mvaddstr(div_bot, 0, "├");
    draw_hline_utf8(div_bot, 1, cols - 2);
    mvaddstr(div_bot, cols - 1, "┤");
    attroff(COLOR_PAIR(CP_DIM));

    /* Slider area geometry */
    int top_y = 3;
    int bot_y = div_bot - 3;
    app->bar_top = top_y;
    app->bar_bot = bot_y;
    int gain_row = bot_y + 1;
    int freq_row = bot_y + 2;

    bool dual_axis = (cols >= 102);
    int pre_axis_w = dual_axis ? 6 : 0; /* "+18 ┤ " */
    int eq_axis_w = 6;                  /* " +6 ┤ " */
    int pre_w = 5;
    int sep_w = 3;                      /* " │ " */
    int fixed_w = pre_axis_w + pre_w + sep_w + eq_axis_w;
    int inner_w = cols - 2 - fixed_w;
    int band_w = inner_w / NUM_BANDS;
    if (band_w < 2) band_w = 2;
    if (band_w > 5) band_w = 5;

    int total_bands_w = band_w * NUM_BANDS;
    int start_x = 1 + (cols - 2 - (fixed_w + total_bands_w)) / 2;
    if (start_x < 1) start_x = 1;

    int pre_axis_x = start_x;
    int pre_x = pre_axis_x + pre_axis_w;
    int sep_x = pre_x + pre_w + 1;
    int eq_axis_x = sep_x + 2;
    int bands_x = eq_axis_x + eq_axis_w;

    app->pre_x1 = pre_x;
    app->pre_x2 = pre_x + pre_w - 1;

    int h = bot_y - top_y + 1;
    int bar_seam = top_y + h / 2;
    app->bar_seam = bar_seam;

    float sc = app->view_scale;
    attron(COLOR_PAIR(CP_DIM));
    for (int r = top_y; r <= bot_y; r++) {
        if (dual_axis) mvaddstr(r, pre_axis_x + 4, "┤");
        mvaddstr(r, sep_x, "│");
        mvaddstr(r, eq_axis_x + 4, "┤");
    }
    if (dual_axis) {
        mvprintw(top_y, pre_axis_x, "%+3.0f ", PREAMP_MAX);
        if (bar_seam - 1 > top_y && bar_seam - 1 < bot_y)
            mvprintw(bar_seam - 1, pre_axis_x, "  0 ");
        mvprintw(bot_y, pre_axis_x, "%+3.0f ", PREAMP_MIN);
    }
    mvprintw(top_y, eq_axis_x, "%+3.0f ", sc);
    if (bar_seam - 1 > top_y && bar_seam - 1 < bot_y)
        mvprintw(bar_seam - 1, eq_axis_x, "  0 ");
    mvprintw(bot_y, eq_axis_x, "%+3.0f ", -sc);
    mvaddstr(gain_row, eq_axis_x + 1, "dB");
    mvaddstr(freq_row, eq_axis_x + 1, "Hz");
    attroff(COLOR_PAIR(CP_DIM));

    /* Draw Preamp slider */
    draw_vertical_slider(top_y, bot_y, bar_seam, pre_x, pre_w,
                         disp->preamp_db, PREAMP_MIN, PREAMP_MAX,
                         app->sel == -1, bars_dim);
    attron(COLOR_PAIR(app->sel == -1 ? CP_BRIGHT : CP_DEFAULT) | (app->sel == -1 ? A_BOLD : 0));
    mvprintw(gain_row, pre_x, "%+5.1f", disp->preamp_db);
    mvprintw(freq_row, pre_x, " PRE ");
    attroff(COLOR_PAIR(app->sel == -1 ? CP_BRIGHT : CP_DEFAULT) | (app->sel == -1 ? A_BOLD : 0));

    /* Draw 20 Band sliders */
    for (int i = 0; i < NUM_BANDS; i++) {
        int bx = bands_x + i * band_w;
        app->band_x1[i] = bx;
        app->band_x2[i] = bx + band_w - 1;

        bool is_sel = (app->sel == i);
        draw_vertical_slider(top_y, bot_y, bar_seam, bx, band_w,
                             disp->bands[i].gain, -sc, sc,
                             is_sel, bars_dim);

        int cp = is_sel ? CP_BRIGHT : (fabsf(disp->bands[i].gain) > 0.05f ? CP_DEFAULT : CP_DIM);
        attr_t a = COLOR_PAIR(cp) | (is_sel ? A_BOLD : 0);
        attron(a);

        char gbuf[12], fbuf[12];
        float g = disp->bands[i].gain;
        if (band_w >= 4) {
            if (fabsf(g) < 0.05f) snprintf(gbuf, sizeof(gbuf), "  0 ");
            else if (fabsf(g - roundf(g)) < 0.05f) snprintf(gbuf, sizeof(gbuf), "%+3.0f ", g);
            else snprintf(gbuf, sizeof(gbuf), "%+4.1f", g);
        } else {
            if (fabsf(g) < 0.05f) snprintf(gbuf, sizeof(gbuf), " 0");
            else snprintf(gbuf, sizeof(gbuf), "%+2.0f", g);
        }
        mvaddnstr(gain_row, bx, gbuf, band_w);

        format_freq_short(disp->bands[i].freq, fbuf, sizeof(fbuf));
        int pad = (band_w - (int)strlen(fbuf)) / 2;
        if (pad < 0) pad = 0;
        mvaddnstr(freq_row, bx + pad, fbuf, band_w - pad);
        attroff(a);
    }

    /* Row div_bot + 1: Detail / status / inline input */
    int info_y = div_bot + 1;
    if (app->mode == MODE_INPUT) {
        const char *prompt = "Value: ";
        if (app->input_kind == INPUT_FREQ) prompt = "Frequency (20-20000 Hz): ";
        else if (app->input_kind == INPUT_Q) prompt = "Q factor (0.10-18.00): ";
        else if (app->input_kind == INPUT_GAIN) prompt = "Gain (dB): ";
        else if (app->input_kind == INPUT_SAVE_PRESET) prompt = "Save preset name: ";

        attron(COLOR_PAIR(CP_BRIGHT) | A_BOLD);
        mvprintw(info_y, 2, "%s%s_", prompt, app->input_buf);
        attroff(COLOR_PAIR(CP_BRIGHT) | A_BOLD);
        attron(COLOR_PAIR(CP_DIM));
        if (cols >= 60) mvaddstr(info_y, cols - 27, "Enter: Apply  Esc: Cancel");
        attroff(COLOR_PAIR(CP_DIM));
    } else if (app->status_msg[0] && now_ms() < app->status_until) {
        attron(COLOR_PAIR(CP_GREEN) | A_BOLD);
        mvaddnstr(info_y, 2, app->status_msg, cols - 4);
        attroff(COLOR_PAIR(CP_GREEN) | A_BOLD);
    } else {
        if (app->sel < 0) {
            attron(COLOR_PAIR(CP_BRIGHT) | A_BOLD);
            mvprintw(info_y, 2, "Preamp (Master Gain)");
            attroff(COLOR_PAIR(CP_BRIGHT) | A_BOLD);
            attron(COLOR_PAIR(CP_DEFAULT));
            printw(" · %+.1f dB (×%.3f)  ", disp->preamp_db, db_to_mult(disp->preamp_db));
            attroff(COLOR_PAIR(CP_DEFAULT));
        } else {
            const Band *b = &disp->bands[app->sel];
            attron(COLOR_PAIR(CP_BRIGHT) | A_BOLD);
            mvprintw(info_y, 2, "Band %02d", app->sel + 1);
            attroff(COLOR_PAIR(CP_BRIGHT) | A_BOLD);
            attron(COLOR_PAIR(CP_DEFAULT));
            printw(" · %.2f Hz · Gain: %+.1f dB · Q: %.2f", b->freq, b->gain, b->q);
            attroff(COLOR_PAIR(CP_DEFAULT));
        }

        int rx = cols - 2;
        struct { const char *lbl; int act; bool band_only; } rbtns[] = {
            { "[0] Zero", ACT_ZERO, false },
            { "[Q] Q", ACT_EDIT_Q, true },
            { "[f] Freq", ACT_EDIT_FREQ, true },
        };
        for (int i = 0; i < 3; i++) {
            if (rbtns[i].band_only && app->sel < 0) continue;
            int lw = (int)strlen(rbtns[i].lbl);
            rx -= lw;
            if (rx <= 48) break;
            attron(COLOR_PAIR(CP_DIM));
            mvaddstr(info_y, rx, rbtns[i].lbl);
            attroff(COLOR_PAIR(CP_DIM));
            add_region(app, info_y, rx, rx + lw - 1, rbtns[i].act);
            rx -= 2;
        }
    }

    /* Row rows - 2: Clean 7-pill action toolbar */
    int btn_y = rows - 2;
    char zoom_lbl[24];
    snprintf(zoom_lbl, sizeof(zoom_lbl), " [z] ±%.0fdB ", app->view_scale);
    struct { const char *lbl; int act; } btns[] = {
        { " [b] Bypass ", ACT_BYPASS },
        { " [x] A/B ", ACT_AB },
        { " [a] Auto-Pre ", ACT_AUTOPRE },
        { " [r] Flat ", ACT_FLAT },
        { zoom_lbl, ACT_ZOOM },
        { " [p] Presets ", ACT_PRESETS },
        { " [s] Save ", ACT_SAVE },
    };
    int bx = 2;
    for (int i = 0; i < 7; i++) {
        int lw = utf8_cols(btns[i].lbl);
        if (bx + lw >= cols - 2) break;
        bool hi = (btns[i].act == ACT_SAVE && any_unsaved) ||
                  (btns[i].act == ACT_BYPASS && prof->st.bypassed) ||
                  (btns[i].act == ACT_AB && app->ab_active);
        attron(COLOR_PAIR(hi ? CP_BTN_ACTIVE : CP_BTN));
        mvaddstr(btn_y, bx, btns[i].lbl);
        attroff(COLOR_PAIR(hi ? CP_BTN_ACTIVE : CP_BTN));
        add_region(app, btn_y, bx, bx + lw - 1, btns[i].act);
        bx += lw + 1;
    }
    const char *hint = "u:Undo · d:Devices · q:Quit";
    int hint_w = 27; /* two '·' chars: 29 bytes, 27 display cols */
    if (cols - bx >= hint_w + 3) {
        attron(COLOR_PAIR(CP_DIM));
        mvaddstr(btn_y, cols - hint_w - 2, hint);
        attroff(COLOR_PAIR(CP_DIM));
    }

    /* Presets Modal */
    if (app->mode == MODE_PRESETS) {
        int mw = 48;
        int mh = (app->preset_count > 0 ? app->preset_count : 1) + 6;
        if (mh > rows - 4) mh = rows - 4;
        if (mh < 8) mh = 8;
        int my = (rows - mh) / 2;
        int mx = (cols - mw) / 2;
        app->modal_y = my; app->modal_x = mx; app->modal_h = mh; app->modal_w = mw;

        for (int r = my; r < my + mh; r++) {
            move(r, mx);
            for (int c = 0; c < mw; c++) addch(' ');
        }
        attron(COLOR_PAIR(CP_BRIGHT));
        draw_box_utf8(my, mx, mh, mw);
        mvaddstr(my, mx + 2, " Presets (AutoEQ / APO .txt) ");
        attroff(COLOR_PAIR(CP_BRIGHT));

        int list_h = mh - 4;
        int start_idx = (app->preset_sel >= list_h) ? (app->preset_sel - list_h + 1) : 0;

        if (app->preset_count == 0) {
            attron(COLOR_PAIR(CP_DIM));
            mvaddstr(my + 2, mx + 3, "(No presets in eq-presets/)");
            attroff(COLOR_PAIR(CP_DIM));
        } else {
            for (int i = 0; i < list_h && (start_idx + i) < app->preset_count; i++) {
                int idx = start_idx + i;
                bool sel = (idx == app->preset_sel);
                if (sel) attron(COLOR_PAIR(CP_BRIGHT) | A_REVERSE | A_BOLD);
                else attron(COLOR_PAIR(CP_DEFAULT));
                mvprintw(my + 1 + i, mx + 2, " %-*.*s ", mw - 6, mw - 6, app->preset_names[idx]);
                if (sel) attroff(COLOR_PAIR(CP_BRIGHT) | A_REVERSE | A_BOLD);
                else attroff(COLOR_PAIR(CP_DEFAULT));
            }
        }

        attron(COLOR_PAIR(CP_DIM));
        mvaddstr(my + mh - 3, mx, "├");
        draw_hline_utf8(my + mh - 3, mx + 1, mx + mw - 2);
        mvaddstr(my + mh - 3, mx + mw - 1, "┤");
        mvaddstr(my + mh - 2, mx + 2, "Enter/Click: Load   n: Save As   Esc: Back");
        attroff(COLOR_PAIR(CP_DIM));
    }

    /* Per-Device Profiles Modal */
    if (app->mode == MODE_DEVICES) {
        int mw = 56;
        int mh = (app->dev_count > 0 ? app->dev_count : 1) + 6;
        if (mh > rows - 4) mh = rows - 4;
        if (mh < 8) mh = 8;
        int my = (rows - mh) / 2;
        int mx = (cols - mw) / 2;
        app->modal_y = my; app->modal_x = mx; app->modal_h = mh; app->modal_w = mw;

        for (int r = my; r < my + mh; r++) {
            move(r, mx);
            for (int c = 0; c < mw; c++) addch(' ');
        }
        attron(COLOR_PAIR(CP_BRIGHT));
        draw_box_utf8(my, mx, mh, mw);
        mvaddstr(my, mx + 2, " Output Devices (Auto-Routed Smart EQ) ");
        attroff(COLOR_PAIR(CP_BRIGHT));

        HwSink active_sink;
        bool has_active = pw_client_get_active_sink(&app->pw, &active_sink);

        int list_h = mh - 4;
        int start_idx = (app->dev_sel >= list_h) ? (app->dev_sel - list_h + 1) : 0;

        for (int i = 0; i < list_h && (start_idx + i) < app->dev_count; i++) {
            int idx = start_idx + i;
            DevMenuItem *it = &app->dev_items[idx];
            bool sel = (idx == app->dev_sel);
            char line[96];

            if (!it->is_add) {
                EqProfile *dp = &app->profiles[it->profile_idx];
                bool is_cur = (it->profile_idx == app->cur_prof);
                bool is_act = has_active && profile_matches_sink(dp, &active_sink);
                bool online = pw_client_node_online(&app->pw, dp->node_name);
                const char *tag = !online ? "[offline]"
                                : dp->st.bypassed ? "[bypass]"
                                : is_act ? "[active]" : "[ready]";
                snprintf(line, sizeof(line), "%s %-35.35s %10s",
                         is_cur ? "●" : "○", dp->label, tag);
                if (sel) attron(COLOR_PAIR(CP_BRIGHT) | A_REVERSE | A_BOLD);
                else attron(COLOR_PAIR(is_act ? CP_GREEN : CP_DEFAULT));
            } else {
                snprintf(line, sizeof(line), "+ Add: %-35.35s", it->sink.description);
                if (sel) attron(COLOR_PAIR(CP_BRIGHT) | A_REVERSE | A_BOLD);
                else attron(COLOR_PAIR(CP_YELLOW));
            }

            int extra_bytes = (int)strlen(line) - utf8_cols(line);
            mvprintw(my + 1 + i, mx + 2, " %-*.*s ",
                     mw - 6 + extra_bytes, mw - 6 + extra_bytes, line);
            if (sel) attroff(COLOR_PAIR(CP_BRIGHT) | A_REVERSE | A_BOLD);
            else attroff(COLOR_PAIR(CP_DEFAULT));
        }

        attron(COLOR_PAIR(CP_DIM));
        mvaddstr(my + mh - 3, mx, "├");
        draw_hline_utf8(my + mh - 3, mx + 1, mx + mw - 2);
        mvaddstr(my + mh - 3, mx + mw - 1, "┤");
        mvaddstr(my + mh - 2, mx + 2, "Enter/Click: Select/Add   Del/x: Remove   Esc: Back");
        attroff(COLOR_PAIR(CP_DIM));
    }

    refresh();
}

/* =========================================================================
 * Input Handling (Keyboard + ncspot-style Mouse)
 * ========================================================================= */

static int hit_slider_col(const App *app, int x) {
    if (x >= app->pre_x1 && x <= app->pre_x2) return -1;
    for (int i = 0; i < NUM_BANDS; i++) {
        if (x >= app->band_x1[i] && x <= app->band_x2[i]) return i;
    }
    return -99;
}

static bool handle_action(App *app, int act) {
    EqProfile *p = cur_profile(app);
    switch (act) {
    case ACT_BYPASS:    do_toggle_bypass(app); break;
    case ACT_AB:        do_toggle_ab(app); break;
    case ACT_AUTOPRE:   do_auto_preamp(app); break;
    case ACT_FLAT:      do_flatten(app); break;
    case ACT_ZOOM:      do_cycle_zoom(app); break;
    case ACT_PRESETS:   scan_presets(app); app->mode = MODE_PRESETS; break;
    case ACT_DEVICES:   build_dev_menu(app); app->dev_sel = app->cur_prof; app->mode = MODE_DEVICES; break;
    case ACT_SAVE:      do_save(app); break;
    case ACT_EDIT_FREQ: if (app->sel >= 0) start_input(app, INPUT_FREQ); break;
    case ACT_EDIT_Q:    if (app->sel >= 0) start_input(app, INPUT_Q); break;
    case ACT_ZERO:
        exit_ab_mode(app, false);
        undo_push(app, -99);
        if (app->sel < 0) { p->st.preamp_db = 0.0f; mark_dirty(app, -1); }
        else { p->st.bands[app->sel].gain = 0.0f; mark_dirty(app, app->sel); }
        maybe_push_pw(app, true);
        break;
    default: break;
    }
    return false;
}

static void activate_dev_menu_item(App *app) {
    if (app->dev_count <= 0 || app->dev_sel < 0 || app->dev_sel >= app->dev_count) return;
    DevMenuItem *it = &app->dev_items[app->dev_sel];
    if (!it->is_add) {
        switch_to_profile(app, it->profile_idx);
        app->mode = MODE_NORMAL;
    } else {
        add_profile_for_sink(app, &it->sink);
    }
}

static bool handle_mouse(App *app, MEVENT *ev) {
    if (app->mode == MODE_INPUT) {
        if (ev->bstate & (BUTTON1_PRESSED | BUTTON1_CLICKED))
            app->mode = MODE_NORMAL;
        return false;
    }

    if (app->mode == MODE_PRESETS || app->mode == MODE_DEVICES) {
        int *sel = (app->mode == MODE_PRESETS) ? &app->preset_sel : &app->dev_sel;
        int cnt = (app->mode == MODE_PRESETS) ? app->preset_count : app->dev_count;
        if (ev->bstate & BUTTON4_PRESSED) {
            if (*sel > 0) (*sel)--;
            return false;
        }
        if (ev->bstate & BUTTON5_PRESSED) {
            if (*sel < cnt - 1) (*sel)++;
            return false;
        }
        if (ev->bstate & (BUTTON1_PRESSED | BUTTON1_CLICKED)) {
            if (ev->y < app->modal_y || ev->y >= app->modal_y + app->modal_h ||
                ev->x < app->modal_x || ev->x >= app->modal_x + app->modal_w) {
                app->mode = MODE_NORMAL;
                return false;
            }
            int list_h = app->modal_h - 4;
            int start_idx = (*sel >= list_h) ? (*sel - list_h + 1) : 0;
            int row_off = ev->y - (app->modal_y + 1);
            if (row_off >= 0 && row_off < list_h) {
                int idx = start_idx + row_off;
                if (idx >= 0 && idx < cnt) {
                    *sel = idx;
                    if (app->mode == MODE_PRESETS) load_selected_preset(app);
                    else activate_dev_menu_item(app);
                }
            }
        }
        return false;
    }

    if (ev->bstate & BUTTON1_RELEASED) {
        if (app->dragging) {
            app->dragging = false;
            maybe_push_pw(app, true);
        }
        return false;
    }

    if (ev->bstate & (BUTTON2_PRESSED | BUTTON2_CLICKED | BUTTON3_PRESSED | BUTTON3_CLICKED)) {
        int col = hit_slider_col(app, ev->x);
        if (col != -99 && ev->y >= app->bar_top && ev->y <= app->bar_bot + 2) {
            app->sel = col;
            handle_action(app, ACT_ZERO);
        }
        return false;
    }

    if (ev->bstate & (BUTTON4_PRESSED | BUTTON5_PRESSED)) {
        int col = hit_slider_col(app, ev->x);
        if (col != -99) {
            app->sel = col;
            do_adjust_col(app, col, (ev->bstate & BUTTON4_PRESSED) ? 0.5f : -0.5f);
        }
        return false;
    }

    if (ev->bstate & (BUTTON1_PRESSED | BUTTON1_CLICKED)) {
        for (int i = 0; i < app->region_count; i++) {
            ClickRegion *r = &app->regions[i];
            if (ev->y == r->y && ev->x >= r->x1 && ev->x <= r->x2) {
                return handle_action(app, r->action);
            }
        }
        int col = hit_slider_col(app, ev->x);
        if (col != -99 && ev->y >= app->bar_top && ev->y <= app->bar_bot + 2) {
            app->sel = col;
            if (ev->y <= app->bar_bot) {
                undo_push(app, -99);
                do_set_col_from_y(app, col, ev->y);
                if (ev->bstate & BUTTON1_PRESSED) app->dragging = true;
                else maybe_push_pw(app, true);
            }
        }
        return false;
    }

    if (app->dragging && (ev->bstate & REPORT_MOUSE_POSITION)) {
        int col = hit_slider_col(app, ev->x);
        if (col != -99) {
            app->sel = col;
            int cy = ev->y;
            if (cy < app->bar_top) cy = app->bar_top;
            if (cy > app->bar_bot) cy = app->bar_bot;
            do_set_col_from_y(app, col, cy);
        }
    }
    return false;
}

static bool handle_key(App *app, int ch) {
    if (ch == KEY_MOUSE) {
        MEVENT ev;
        if (getmouse(&ev) == OK) return handle_mouse(app, &ev);
        return false;
    }
    if (ch == KEY_RESIZE) return false;

    if (app->mode == MODE_INPUT) {
        if (ch == 27) {
            app->mode = MODE_NORMAL;
        } else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            commit_input(app);
        } else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (app->input_len > 0) app->input_buf[--app->input_len] = '\0';
        } else if (ch >= 32 && ch < 127 && app->input_len < (int)sizeof(app->input_buf) - 1) {
            bool ok = (app->input_kind == INPUT_SAVE_PRESET)
                ? (isalnum(ch) || ch == '-' || ch == '_' || ch == ' ')
                : (isdigit(ch) || ch == '.' || ch == '-' || ch == '+');
            if (ok) {
                app->input_buf[app->input_len++] = (char)ch;
                app->input_buf[app->input_len] = '\0';
            }
        }
        return false;
    }

    if (app->mode == MODE_PRESETS) {
        if (ch == 27 || ch == 'p' || ch == 'q') {
            app->mode = MODE_NORMAL;
        } else if (ch == KEY_UP || ch == 'k') {
            if (app->preset_sel > 0) app->preset_sel--;
        } else if (ch == KEY_DOWN || ch == 'j') {
            if (app->preset_sel < app->preset_count - 1) app->preset_sel++;
        } else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            load_selected_preset(app);
        } else if (ch == 'n' || ch == 'S') {
            start_input(app, INPUT_SAVE_PRESET);
        }
        return false;
    }

    if (app->mode == MODE_DEVICES) {
        if (ch == 27 || ch == 'd' || ch == 'q') {
            app->mode = MODE_NORMAL;
        } else if (ch == KEY_UP || ch == 'k') {
            if (app->dev_sel > 0) app->dev_sel--;
        } else if (ch == KEY_DOWN || ch == 'j') {
            if (app->dev_sel < app->dev_count - 1) app->dev_sel++;
        } else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            activate_dev_menu_item(app);
        } else if (ch == KEY_DC || ch == 'x') {
            remove_selected_device_profile(app);
        }
        return false;
    }

    /* Normal mode */
    switch (ch) {
    case 'q': case 27: return true;
    case KEY_LEFT: case 'h':
        if (app->sel > -1) app->sel--;
        break;
    case KEY_RIGHT: case 'l':
        if (app->sel < NUM_BANDS - 1) app->sel++;
        break;
    case KEY_HOME: case '^':
        app->sel = -1;
        break;
    case KEY_END: case '$':
        app->sel = NUM_BANDS - 1;
        break;
    case KEY_UP: case 'k':
        do_adjust_col(app, app->sel, 0.5f);
        break;
    case KEY_DOWN: case 'j':
        do_adjust_col(app, app->sel, -0.5f);
        break;
    case KEY_PPAGE: case 'K': case KEY_SR:
        do_adjust_col(app, app->sel, 2.0f);
        break;
    case KEY_NPAGE: case 'J': case KEY_SF:
        do_adjust_col(app, app->sel, -2.0f);
        break;
    case '0':
        handle_action(app, ACT_ZERO);
        break;
    case ' ': case 'b':
        handle_action(app, ACT_BYPASS);
        break;
    case 'x':
        handle_action(app, ACT_AB);
        break;
    case 'u':
        do_undo(app);
        break;
    case 'd': case '\t':
        handle_action(app, ACT_DEVICES);
        break;
    case 'a':
        handle_action(app, ACT_AUTOPRE);
        break;
    case 'r':
        handle_action(app, ACT_FLAT);
        break;
    case 'z':
        handle_action(app, ACT_ZOOM);
        break;
    case 'p':
        handle_action(app, ACT_PRESETS);
        break;
    case 's':
        handle_action(app, ACT_SAVE);
        break;
    case 'S':
        start_input(app, INPUT_SAVE_PRESET);
        break;
    case 'f':
        if (app->sel >= 0) start_input(app, INPUT_FREQ);
        break;
    case 'Q':
        if (app->sel >= 0) start_input(app, INPUT_Q);
        break;
    case 'g':
        start_input(app, INPUT_GAIN);
        break;
    default:
        break;
    }
    return false;
}

/* =========================================================================
 * CLI & Entrypoint
 * ========================================================================= */

static void usage(void) {
    printf("Usage: pweq [OPTION]\n"
           "  (no args)        Open interactive ncurses EQ TUI\n"
           "  --toggle         Toggle live EQ bypass for active output device\n"
           "  --on             Enable live EQ for active output device\n"
           "  --off            Bypass live EQ for active output device\n"
           "  --status         Print active output device EQ status\n"
           "  --devices        List configured per-device profiles & active sink\n"
           "  --load <preset>  Load APO preset onto active device live & save\n"
           "  -h, --help       Show this help\n");
}

static int run_cli(int argc, char **argv) {
    const char *cmd = argv[1];
    if (strcmp(cmd, "-h") == 0 || strcmp(cmd, "--help") == 0) {
        usage();
        return 0;
    }

    char conf[512], pdir[512];
    get_conf_path(conf, sizeof(conf));
    get_presets_dir(pdir, sizeof(pdir));

    EqProfile profiles[MAX_PROFILES];
    int pcount = load_conf_profiles(conf, profiles, MAX_PROFILES);

    PwClient pw;
    if (!pw_client_connect(&pw)) {
        if (strcmp(cmd, "--status") == 0) { puts("offline"); return 1; }
        fprintf(stderr, "pweq: cannot connect to PipeWire.\n");
        return 1;
    }

    sync_profiles_with_live(profiles, &pcount, &pw);
    if (pcount == 0) {
        if (strcmp(cmd, "--status") == 0) puts("offline");
        else fprintf(stderr, "pweq: no PipeWire EQ nodes found.\n");
        pw_client_disconnect(&pw);
        return 1;
    }

    int idx = find_profile_for_active_sink(profiles, pcount, &pw);
    EqProfile *prof = &profiles[idx];
    bool online = pw_client_node_online(&pw, prof->node_name);

    int rc = 0;
    if (strcmp(cmd, "--devices") == 0) {
        HwSink act;
        bool has_act = pw_client_get_active_sink(&pw, &act);
        if (has_act) printf("Active sink: %s (%s)\n", act.description, act.node_name);
        for (int i = 0; i < pcount; i++) {
            bool on = pw_client_node_online(&pw, profiles[i].node_name);
            printf("  %s %-24s  node=%-32s  %s%s\n",
                   (i == idx) ? "*" : " ",
                   profiles[i].label,
                   profiles[i].node_name,
                   on ? (profiles[i].st.bypassed ? "bypassed" : "active") : "offline",
                   profile_is_global(&profiles[i]) ? " (fallback)" : "");
        }
    } else if (!online) {
        if (strcmp(cmd, "--status") == 0) puts("offline");
        else fprintf(stderr, "pweq: node '%s' offline.\n", prof->node_name);
        rc = 1;
    } else if (strcmp(cmd, "--status") == 0) {
        printf("%s: %s\n", prof->label, prof->st.bypassed ? "bypassed" : "active");
    } else if (strcmp(cmd, "--toggle") == 0) {
        bool next = !prof->st.bypassed;
        pw_client_set_bypass(&pw, prof->node_name, next, true, true);
        printf("%s: %s\n", prof->label, next ? "bypassed" : "active");
    } else if (strcmp(cmd, "--on") == 0) {
        pw_client_set_bypass(&pw, prof->node_name, false, true, true);
        printf("%s: active\n", prof->label);
    } else if (strcmp(cmd, "--off") == 0) {
        pw_client_set_bypass(&pw, prof->node_name, true, true, true);
        printf("%s: bypassed\n", prof->label);
    } else if (strcmp(cmd, "--load") == 0 && argc >= 3) {
        char path[640];
        if (strchr(argv[2], '/')) snprintf(path, sizeof(path), "%s", argv[2]);
        else snprintf(path, sizeof(path), "%s/%s.txt", pdir, argv[2]);

        if (!load_apo_preset(path, &prof->st)) {
            fprintf(stderr, "pweq: failed to load preset '%s'\n", path);
            rc = 1;
        } else {
            uint32_t all = (1u << (NUM_BANDS + 1)) - 1u;
            pw_client_push_controls(&pw, prof->node_name, &prof->st, all, true);
            save_conf_profiles(conf, profiles, pcount);
            printf("loaded %s onto %s (preamp %+.1f dB)\n", argv[2], prof->label, prof->st.preamp_db);
        }
    } else {
        usage();
        rc = 2;
    }

    pw_client_disconnect(&pw);
    return rc;
}

int main(int argc, char **argv) {
    if (argc >= 2) return run_cli(argc, argv);

    setlocale(LC_ALL, "");
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    App app;
    memset(&app, 0, sizeof(app));
    app.sel = 0;
    app.undo_last_col = -99;
    get_conf_path(app.conf_path, sizeof(app.conf_path));
    get_presets_dir(app.presets_dir, sizeof(app.presets_dir));

    app.profile_count = load_conf_profiles(app.conf_path, app.profiles, MAX_PROFILES);
    if (pw_client_connect(&app.pw)) {
        sync_profiles_with_live(app.profiles, &app.profile_count, &app.pw);
    }
    if (app.profile_count == 0) {
        EqProfile *p = &app.profiles[0];
        init_flat_state(&p->st);
        snprintf(p->label, sizeof(p->label), "Global (Fallback)");
        snprintf(p->node_name, sizeof(p->node_name), "%s", EQ_NODE_PREFIX);
        p->saved_st = p->st;
        app.profile_count = 1;
    }
    app.cur_prof = find_profile_for_active_sink(app.profiles, app.profile_count, &app.pw);
    auto_pick_scale(&app);

    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(0);
    set_escdelay(25);
    timeout(50);

    if (has_colors()) {
        start_color();
        use_default_colors();
        short c_dim = (COLORS >= 16) ? 8 : COLOR_WHITE;
        short c_bri = (COLORS >= 16) ? 15 : COLOR_WHITE;
        init_pair(CP_DEFAULT,    COLOR_WHITE,  -1);
        init_pair(CP_DIM,        c_dim,        -1);
        init_pair(CP_BRIGHT,     c_bri,        -1);
        init_pair(CP_GREEN,      COLOR_GREEN,  -1);
        init_pair(CP_YELLOW,     COLOR_YELLOW, -1);
        init_pair(CP_RED,        COLOR_RED,    -1);
        init_pair(CP_BTN,        COLOR_WHITE,  0);
        init_pair(CP_BTN_ACTIVE, COLOR_BLACK,  COLOR_WHITE);
        init_pair(CP_BAR_SEL,    c_bri,        -1);
    }

    mousemask(ALL_MOUSE_EVENTS | REPORT_MOUSE_POSITION, NULL);
    mouseinterval(0);
    fputs("\033[?1002h\033[?1006h", stdout);
    fflush(stdout);

    while (!g_quit) {
        render(&app);
        int ch = getch();
        if (ch != ERR) {
            if (handle_key(&app, ch)) break;
        }
        maybe_push_pw(&app, false);
    }

    /* Always restore A before exiting if user quit while previewing A/B */
    exit_ab_mode(&app, true);
    maybe_push_pw(&app, true);

    fputs("\033[?1002l\033[?1006l", stdout);
    fflush(stdout);
    endwin();
    pw_client_disconnect(&app.pw);
    return 0;
}
