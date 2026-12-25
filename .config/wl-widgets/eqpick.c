/*
 * eqpick — Pure-Wayland 20-Band Parametric Equalizer built on wl_card.h + libpipewire-0.3
 *
 * Uses the shared WirePlumber smart-filter backend (pweq_core.h): 0 background daemons, 0 MB idle.
 * Solid OLED #09090b modal, exact RBJ summed frequency curve, 20 interactive vertical faders,
 * per-device profiles, loudness-matched A/B compare, Auto-Preamp, undo stack, AutoEQ presets.
 */

#include "wl_card.h"
#include "../pipewire/pweq_core.h"

#define EQ_W        796.0
#define EQ_H        408.0
#define PAD_X       18.0
#define PAD_TOP     14.0
#define PAD_BOT     14.0
#define HDR_H       28.0
#define CURVE_H     116.0
#define FADER_TOP_G 14.0
#define BTN_SZ      24.0
#define FADER_DB    12.0  /* visual slider span ±12 dB; scroll/keys allow ±15 dB */
#define DRAWER_ROW  30.0
#define PRE_COL_W   42.0
#define PRE_SEP_GAP 14.0
#define BAND_NONE   (-2)
#define BAND_PREAMP (-1)

typedef enum {
    VIEW_MAIN = 0,
    VIEW_PRESETS,
    VIEW_PROFILES,
} EqView;

typedef struct {
    bool is_add;
    int prof_idx;
    HwSink sink;
} ProfMenuItem;

typedef struct {
    PwClient pw;
    char conf_path[512];
    char presets_dir[512];

    EqProfile profiles[MAX_PROFILES];
    int nprof;
    int cur;

    /* Presets & profile picker */
    EqView view;
    char presets[MAX_PRESETS][128];
    int npresets;
    bool ask_save_preset;
    char save_name[64];
    size_t save_len;
    ProfMenuItem pmenu[MAX_PROFILES + MAX_SINKS];
    int npmenu;
    int drawer_hov;
    int drawer_kb;
    double drawer_scroll;
    double drawer_max_scroll;

    /* Undo & A/B compare */
    EqState undo[UNDO_MAX];
    int nundo;
    bool ab_active;
    EqState ab_saved;

    /* Live PipeWire push throttling */
    uint32_t dirty_mask;
    double last_push_ms;
    bool need_conf_save;

    /* Layout geometry */
    double curve_x, curve_y, curve_w, curve_h;
    double pre_col_x, pre_col_w, pre_sep_x;
    double fader_x, fader_y, fader_w, fader_h;
    double col_w, track_y0, track_y1;

    /* Floating overlay menu rect */
    double menu_x, menu_y, menu_w, menu_h;

    /* Header hit boxes */
    double prof_x, prof_y, prof_w, prof_h;
    double ab_x, ab_y, ab_w, ab_h;
    double preset_x, preset_y;
    double undo_x, undo_y;
    double flat_x, flat_y;
    double sw_x, sw_y;

    /* Interaction */
    int sel_band;     /* BAND_NONE (-2), BAND_PREAMP (-1), or 0..19 */
    int hov_band;     /* BAND_NONE (-2), BAND_PREAMP (-1), or 0..19 */
    bool hov_prof, hov_ab, hov_preset, hov_undo, hov_flat, hov_sw;
    bool dragging;
    int drag_band;
    bool undo_pushed_for_drag;
} EqApp;

static EqProfile *cur_prof(EqApp *s) {
    if (s->nprof <= 0) return NULL;
    if (s->cur < 0) s->cur = 0;
    if (s->cur >= s->nprof) s->cur = s->nprof - 1;
    return &s->profiles[s->cur];
}

static void push_undo(EqApp *s) {
    EqProfile *p = cur_prof(s);
    if (!p) return;
    if (s->nundo >= UNDO_MAX) {
        memmove(&s->undo[0], &s->undo[1], (UNDO_MAX - 1) * sizeof(EqState));
        s->nundo = UNDO_MAX - 1;
    }
    s->undo[s->nundo++] = p->st;
}

static void cancel_ab(EqApp *s) {
    if (!s->ab_active) return;
    EqProfile *p = cur_prof(s);
    if (p) p->st = s->ab_saved;
    s->ab_active = false;
}

static void flush_pw(EqApp *s, bool force) {
    EqProfile *p = cur_prof(s);
    if (!p || s->dirty_mask == 0) return;
    double now = wl_now_ms();
    if (!force && (now - s->last_push_ms) < 40.0) return;
    pw_client_push_controls(&s->pw, p->node_name, &p->st, s->dirty_mask, false);
    s->dirty_mask = 0;
    s->last_push_ms = now;
}

static void mark_all_dirty(EqApp *s) {
    EqProfile *p = cur_prof(s);
    if (!p) return;
    p->dirty_save = true;
    s->need_conf_save = true;
    s->dirty_mask = ((1u << (NUM_BANDS + 1)) - 1u);
}

static void mark_band_dirty(EqApp *s, int b) {
    EqProfile *p = cur_prof(s);
    if (!p) return;
    p->dirty_save = true;
    s->need_conf_save = true;
    s->dirty_mask |= (1u << b);
}

static void mark_preamp_dirty(EqApp *s) {
    EqProfile *p = cur_prof(s);
    if (!p) return;
    p->dirty_save = true;
    s->need_conf_save = true;
    s->dirty_mask |= (1u << NUM_BANDS);
}

static void auto_preamp(EqApp *s) {
    EqProfile *p = cur_prof(s);
    if (!p) return;
    cancel_ab(s);
    push_undo(s);
    float peak = compute_curve_peak_db(&p->st);
    float target = (peak > 0.05f) ? (-ceilf(peak * 10.0f) / 10.0f) : 0.0f;
    p->st.preamp_db = clampf(target, PREAMP_MIN, PREAMP_MAX);
    mark_preamp_dirty(s);
    flush_pw(s, true);
}

static void toggle_bypass(EqApp *s) {
    EqProfile *p = cur_prof(s);
    if (!p) return;
    cancel_ab(s);
    p->st.bypassed = !p->st.bypassed;
    p->dirty_save = true;
    s->need_conf_save = true;
    pw_client_set_bypass(&s->pw, p->node_name, p->st.bypassed, true, false);
}

static void toggle_ab(EqApp *s) {
    EqProfile *p = cur_prof(s);
    if (!p) return;
    if (!s->ab_active) {
        s->ab_saved = p->st;
        float loud = 0.0f;
        compute_curve_metrics(&p->st, NULL, &loud);
        float comp_pre = clampf(p->st.preamp_db + loud, PREAMP_MIN, PREAMP_MAX);
        for (int i = 0; i < NUM_BANDS; i++) p->st.bands[i].gain = 0.0f;
        p->st.preamp_db = comp_pre;
        s->ab_active = true;
    } else {
        p->st = s->ab_saved;
        s->ab_active = false;
    }
    s->dirty_mask = ((1u << (NUM_BANDS + 1)) - 1u);
    flush_pw(s, true);
}

static void reset_flat(EqApp *s) {
    EqProfile *p = cur_prof(s);
    if (!p) return;
    cancel_ab(s);
    push_undo(s);
    bool byp = p->st.bypassed;
    init_flat_state(&p->st);
    p->st.bypassed = byp;
    mark_all_dirty(s);
    flush_pw(s, true);
}

static void do_undo(EqApp *s) {
    EqProfile *p = cur_prof(s);
    if (!p || s->nundo <= 0) return;
    cancel_ab(s);
    bool old_byp = p->st.bypassed;
    p->st = s->undo[--s->nundo];
    if (p->st.bypassed != old_byp) {
        pw_client_set_bypass(&s->pw, p->node_name, p->st.bypassed, true, false);
    }
    mark_all_dirty(s);
    flush_pw(s, true);
}

static void scan_presets(EqApp *s) {
    s->npresets = 0;
    snprintf(s->presets[s->npresets++], 128, "+ Save current curve as preset");
    snprintf(s->presets[s->npresets++], 128, "Flat");
    DIR *d = opendir(s->presets_dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && s->npresets < MAX_PRESETS) {
        if (e->d_name[0] == '.') continue;
        size_t l = strlen(e->d_name);
        if (l > 4 && strcmp(e->d_name + l - 4, ".txt") == 0) {
            char name[128];
            snprintf(name, sizeof(name), "%.*s", (int)(l - 4), e->d_name);
            if (strcasecmp(name, "flat") == 0) continue;
            snprintf(s->presets[s->npresets++], 128, "%s", name);
        }
    }
    closedir(d);
}

static void build_profile_menu(EqApp *s) {
    s->npmenu = 0;
    for (int i = 0; i < s->nprof; i++) {
        s->pmenu[s->npmenu].is_add = false;
        s->pmenu[s->npmenu].prof_idx = i;
        s->npmenu++;
    }
    HwSink sinks[MAX_SINKS];
    int ns = pw_client_copy_sinks(&s->pw, sinks, MAX_SINKS);
    for (int i = 0; i < ns && s->npmenu < (MAX_PROFILES + MAX_SINKS); i++) {
        bool exists = false;
        for (int j = 0; j < s->nprof; j++) {
            if (!profile_is_global(&s->profiles[j]) && profile_matches_sink(&s->profiles[j], &sinks[i])) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            s->pmenu[s->npmenu].is_add = true;
            s->pmenu[s->npmenu].sink = sinks[i];
            s->npmenu++;
        }
    }
}

static void add_profile_for_sink(EqApp *s, const HwSink *sk) {
    if (s->nprof >= MAX_PROFILES) return;
    EqProfile *np = &s->profiles[s->nprof];
    memset(np, 0, sizeof(*np));
    const char *lbl = sk->nick[0] ? sk->nick : (sk->description[0] ? sk->description : sk->node_name);
    snprintf(np->label, sizeof(np->label), "%.95s", lbl);
    make_slug(lbl, np->slug, sizeof(np->slug));
    if (!np->slug[0]) snprintf(np->slug, sizeof(np->slug), "dev%d", s->nprof);
    if (sk->bluez_addr[0]) {
        snprintf(np->match_key, sizeof(np->match_key), "api.bluez5.address");
        snprintf(np->match_val, sizeof(np->match_val), "%.191s", sk->bluez_addr);
    } else {
        snprintf(np->match_key, sizeof(np->match_key), "node.name");
        snprintf(np->match_val, sizeof(np->match_val), "%.191s", sk->node_name);
    }
    profile_finalize_identity(np);
    init_flat_state(&np->st);
    np->saved_st = np->st;
    s->cur = s->nprof++;
    s->nundo = 0;
    save_conf_profiles(s->conf_path, s->profiles, s->nprof);
    /* Restart PipeWire so the new smart-filter node loads cleanly */
    pid_t p = fork();
    if (p == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        char *av[] = { "systemctl", "--user", "restart", "pipewire", NULL };
        execvp("systemctl", av);
        _exit(127);
    } else if (p > 0) {
        waitpid(p, NULL, WNOHANG);
    }
}

static void format_freq_short(float f, char *buf, size_t sz) {
    if (f >= 10000.0f)      snprintf(buf, sz, "%.0fk", f / 1000.0f);
    else if (f >= 1000.0f)  snprintf(buf, sz, "%.1fk", f / 1000.0f);
    else                    snprintf(buf, sz, "%.0f", f);
}

static void draw_curve(WlCard *card, cairo_t *cr, EqApp *s) {
    const WlTheme *t = &card->theme;
    EqProfile *p = cur_prof(s);
    if (!p) return;
    const EqState *st = &p->st;

    double x = s->curve_x, y = s->curve_y, w = s->curve_w, h = s->curve_h;
    /* Flat on primary plane (#09090b) divided by full-bleed hairlines above & below */
    wl_draw_divider(card, cr, 0, y, 0);
    wl_draw_divider(card, cr, 0, y + h, 0);

    cairo_save(cr);
    cairo_rectangle(cr, x, y + 1.0, w, h - 2.0);
    cairo_clip(cr);

    double pad_v = 14.0;
    double cy0 = y + h * 0.5;
    double half_h = (h - 2.0 * pad_v) * 0.5;
    double span_db = 12.0;

    /* Subtle horizontal dB guides: +6, 0, -6 */
    WlColor gcol = t->border; gcol.a = 0.45;
    double guides[3] = { 6.0, 0.0, -6.0 };
    for (int i = 0; i < 3; i++) {
        double gy = floor(cy0 - (guides[i] / span_db) * half_h) + 0.5;
        cairo_move_to(cr, x, gy);
        cairo_line_to(cr, x + w, gy);
        WlColor lc = gcol;
        if (i == 1) lc.a = 0.9;
        wl_set_color(cr, lc);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
    }

    /* Subtle vertical decade guides: 100 Hz, 1 kHz, 10 kHz */
    double log_min = log(20.0), log_max = log(20000.0);
    double vfreqs[3] = { 100.0, 1000.0, 10000.0 };
    for (int i = 0; i < 3; i++) {
        double fx = x + ((log(vfreqs[i]) - log_min) / (log_max - log_min)) * w;
        double px = floor(fx) + 0.5;
        cairo_move_to(cr, px, y);
        cairo_line_to(cr, px, y + h);
        wl_set_color(cr, gcol);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
    }

    /* Precompute RBJ biquad coefficients for live summed curve */
    const double fs = 48000.0;
    double b0[NUM_BANDS], b1[NUM_BANDS], b2[NUM_BANDS];
    double a0[NUM_BANDS], a1[NUM_BANDS], a2[NUM_BANDS];
    bool active[NUM_BANDS];
    for (int i = 0; i < NUM_BANDS; i++) {
        if (fabsf(st->bands[i].gain) < 0.001f) { active[i] = false; continue; }
        active[i] = true;
        double f0 = clampf(st->bands[i].freq, FREQ_MIN, (float)(fs * 0.49));
        double q  = clampf(st->bands[i].q, Q_MIN, Q_MAX);
        double A  = pow(10.0, (double)st->bands[i].gain / 40.0);
        double w0 = 2.0 * M_PI * f0 / fs;
        double cw = cos(w0), sw = sin(w0);
        double alpha = sw / (2.0 * q);
        b0[i] = 1.0 + alpha * A; b1[i] = -2.0 * cw; b2[i] = 1.0 - alpha * A;
        a0[i] = 1.0 + alpha / A; a1[i] = -2.0 * cw; a2[i] = 1.0 - alpha / A;
    }

    /* Evaluate summed response across curve width */
    const int N = 220;
    double max_db = -100.0;
    cairo_new_sub_path(cr);
    for (int k = 0; k <= N; k++) {
        double frac = (double)k / (double)N;
        double f = exp(log_min + (log_max - log_min) * frac);
        double ww = 2.0 * M_PI * f / fs;
        double c1 = cos(ww), s1 = sin(ww);
        double c2 = cos(2.0 * ww), s2 = sin(2.0 * ww);
        double db = 0.0;
        for (int i = 0; i < NUM_BANDS; i++) {
            if (!active[i]) continue;
            double nr = b0[i] + b1[i] * c1 + b2[i] * c2;
            double ni = -(b1[i] * s1 + b2[i] * s2);
            double dr = a0[i] + a1[i] * c1 + a2[i] * c2;
            double di = -(a1[i] * s1 + a2[i] * s2);
            double num = nr * nr + ni * ni;
            double den = dr * dr + di * di;
            if (den > 1e-18 && num > 1e-18) db += 10.0 * log10(num / den);
        }
        if (db > max_db) max_db = db;
        double draw_db = db + (double)st->preamp_db;
        if (draw_db > span_db) draw_db = span_db;
        if (draw_db < -span_db) draw_db = -span_db;
        double px = x + frac * w;
        double py = cy0 - (draw_db / span_db) * half_h;
        if (k == 0) cairo_move_to(cr, px, py);
        else cairo_line_to(cr, px, py);
    }

    bool muted_curve = st->bypassed || s->ab_active;
    (void)max_db;
    WlColor ccol = muted_curve ? t->muted : t->accent;
    wl_set_color(cr, ccol);
    cairo_set_line_width(cr, 2.0);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_stroke(cr);

    /* Band / Preamp highlight & quiet live telemetry top-right inside curve panel */
    int hi_b = (s->hov_band != BAND_NONE) ? s->hov_band : s->sel_band;
    if (hi_b == BAND_PREAMP) {
        char info[48];
        snprintf(info, sizeof(info), "Preamp  %+.1f dB", (double)st->preamp_db);
        wl_draw_text(card, cr, info, x + w - 4.0, y + 13.0, 10.5, false, t->muted, WL_ALIGN_RIGHT);
    } else if (hi_b >= 0 && hi_b < NUM_BANDS) {
        double f = st->bands[hi_b].freq;
        double frac = (log(f) - log_min) / (log_max - log_min);
        double db = st->bands[hi_b].gain + st->preamp_db;
        if (db > span_db) db = span_db;
        if (db < -span_db) db = -span_db;
        double bx = x + frac * w;
        double by = cy0 - (db / span_db) * half_h;
        wl_draw_dot(cr, bx, by, 5.0, t->bg);
        wl_draw_dot(cr, bx, by, 3.2, muted_curve ? t->muted : t->fg_bright);

        char fb[16], info[64];
        format_freq_short(st->bands[hi_b].freq, fb, sizeof(fb));
        snprintf(info, sizeof(info), "%s Hz  %+.1f dB  Q %.2f",
                 fb, (double)st->bands[hi_b].gain, (double)st->bands[hi_b].q);
        wl_draw_text(card, cr, info, x + w - 4.0, y + 13.0, 10.5, false, t->muted, WL_ALIGN_RIGHT);
    }

    /* Left-edge scale labels (+12 / -12) — zero hover tutorial essays */
    wl_draw_text(card, cr, "+12", x + 2.0, y + 13.0, 9.5, false, t->muted, WL_ALIGN_LEFT);
    wl_draw_text(card, cr, "-12", x + 2.0, y + h - 12.0, 9.5, false, t->muted, WL_ALIGN_LEFT);

    cairo_restore(cr);
}

static void draw_one_fader(WlCard *card, cairo_t *cr, EqApp *s,
                           double col_x, double col_w, double gain_db,
                           const char *label, bool hot, bool muted_curve) {
    const WlTheme *t = &card->theme;
    double cy0 = (s->track_y0 + s->track_y1) * 0.5;
    double half_t = (s->track_y1 - s->track_y0) * 0.5;
    double cx = col_x + col_w * 0.5;

    if (hot) {
        wl_draw_row_bg(card, cr, col_x + 2.0, s->fader_y, col_w - 4.0, s->fader_h, true);
    }

    /* Vertical track */
    wl_rounded_rect(cr, cx - 1.5, s->track_y0, 3.0, s->track_y1 - s->track_y0, 1.5);
    wl_set_color(cr, t->surface_hover);
    cairo_fill(cr);

    /* Subtle 0 dB tick */
    cairo_move_to(cr, floor(cx - 5.0), floor(cy0) + 0.5);
    cairo_line_to(cr, floor(cx + 5.0), floor(cy0) + 0.5);
    wl_set_color(cr, t->border);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    double g = clampf((float)gain_db, (float)-FADER_DB, (float)FADER_DB);
    double ky = cy0 - (g / FADER_DB) * half_t;

    /* Accent fill from 0 dB to knob */
    if (fabs(ky - cy0) > 0.8) {
        double fy0 = ky < cy0 ? ky : cy0;
        double fh  = fabs(ky - cy0);
        wl_rounded_rect(cr, cx - 1.5, fy0, 3.0, fh, 1.5);
        wl_set_color(cr, muted_curve ? t->muted : t->accent);
        cairo_fill(cr);
    }

    /* Knob */
    double kr = hot ? 4.8 : 3.8;
    wl_draw_dot(cr, cx, ky, kr + 1.3, hot ? t->surface_hover : t->bg);
    wl_draw_dot(cr, cx, ky, kr, muted_curve ? t->muted : (hot ? t->fg_bright : t->fg));

    /* Label below */
    wl_draw_text(card, cr, label, cx, s->track_y1 + 18.0, 9.5, hot,
                 hot ? t->fg_bright : t->muted, WL_ALIGN_CENTER);
}

static void draw_faders(WlCard *card, cairo_t *cr, EqApp *s) {
    const WlTheme *t = &card->theme;
    EqProfile *p = cur_prof(s);
    if (!p) return;
    const EqState *st = &p->st;
    bool muted_curve = st->bypassed || s->ab_active;

    /* Dedicated left vertical Preamp fader (matching original TUI pweq layout) */
    bool pre_hot = (s->hov_band == BAND_PREAMP || s->sel_band == BAND_PREAMP ||
                    (s->dragging && s->drag_band == BAND_PREAMP));
    draw_one_fader(card, cr, s, s->pre_col_x, s->pre_col_w, (double)st->preamp_db,
                   "Pre", pre_hot, muted_curve);

    /* Crisp 1px vertical hairline separating Preamp from the 20 frequency bands */
    cairo_move_to(cr, floor(s->pre_sep_x) + 0.5, s->fader_y + 4.0);
    cairo_line_to(cr, floor(s->pre_sep_x) + 0.5, s->fader_y + s->fader_h - 6.0);
    wl_set_color(cr, t->border);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    for (int i = 0; i < NUM_BANDS; i++) {
        double col_x = s->fader_x + i * s->col_w;
        bool hot = (s->hov_band == i || s->sel_band == i || (s->dragging && s->drag_band == i));
        char fl[12];
        format_freq_short(st->bands[i].freq, fl, sizeof(fl));
        draw_one_fader(card, cr, s, col_x, s->col_w, (double)st->bands[i].gain, fl, hot, muted_curve);
    }
}

static void compute_floating_menu_rect(WlCard *card, EqApp *s) {
    double mw = (s->view == VIEW_PROFILES) ? 286.0 : 256.0;
    double mx = (s->view == VIEW_PROFILES) ? s->prof_x : (s->preset_x + BTN_SZ - mw);
    if (mx < PAD_X) mx = PAD_X;
    if (mx + mw > card->card_w - PAD_X) mx = card->card_w - PAD_X - mw;
    double my = PAD_TOP + HDR_H + 6.0;

    double mh;
    if (s->view == VIEW_PRESETS && s->ask_save_preset) {
        mh = 84.0;
    } else {
        int count = (s->view == VIEW_PRESETS) ? s->npresets : s->npmenu;
        if (count < 1) count = 1;
        mh = count * (DRAWER_ROW + 2.0) + 10.0;
        double max_h = card->card_h - my - PAD_BOT;
        if (mh > max_h) mh = max_h;
    }
    s->menu_x = mx;
    s->menu_y = my;
    s->menu_w = mw;
    s->menu_h = mh;
}

static void draw_floating_menu(WlCard *card, cairo_t *cr, EqApp *s) {
    if (s->view == VIEW_MAIN) return;
    const WlTheme *t = &card->theme;
    compute_floating_menu_rect(card, s);

    double mx = s->menu_x, my = s->menu_y, mw = s->menu_w, mh = s->menu_h;

    /* Solid opaque floating overlay card (Specimen 03: zero layout shift, zero backdrop dim) */
    wl_rounded_rect(cr, mx, my, mw, mh, 8.0);
    wl_set_color(cr, t->bg);
    cairo_fill(cr);

    wl_rounded_rect(cr, mx + 0.5, my + 0.5, mw - 1.0, mh - 1.0, 7.5);
    wl_set_color(cr, t->border);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    if (s->view == VIEW_PRESETS && s->ask_save_preset) {
        double ix = mx + 12.0, iw = mw - 24.0, sy = my + 12.0;
        wl_draw_text(card, cr, "Save preset", ix, sy + 7.0, 11.5, true, t->fg_bright, WL_ALIGN_LEFT);
        sy += 22.0;
        wl_rounded_rect(cr, ix + 0.5, sy + 0.5, iw - 1.0, 32.0, t->inner_radius);
        wl_set_color(cr, t->bg); cairo_fill_preserve(cr);
        wl_set_color(cr, t->fg); cairo_set_line_width(cr, 1.0); cairo_stroke(cr);
        wl_draw_icon(card, cr, "❯", ix + 12.0, sy + 16.0, 11.5, true, t->fg_bright);
        double adv = 0.0;
        if (s->save_len > 0) adv = wl_draw_text(card, cr, s->save_name, ix + 24.0, sy + 16.0, 11.5, false, t->fg_bright, WL_ALIGN_LEFT);
        else wl_draw_text(card, cr, "name...", ix + 24.0, sy + 16.0, 11.5, false, t->muted, WL_ALIGN_LEFT);
        wl_set_color(cr, t->fg_bright);
        cairo_rectangle(cr, floor(ix + 24.0 + adv + 1.5), floor(sy + 9.0), 1.5, 14.0);
        cairo_fill(cr);
        return;
    }

    int count = (s->view == VIEW_PRESETS) ? s->npresets : s->npmenu;
    double body_y = my + 5.0;
    double body_h = mh - 10.0;
    double total_h = count * (DRAWER_ROW + 2.0);
    s->drawer_max_scroll = (total_h > body_h) ? (total_h - body_h) : 0.0;
    if (s->drawer_scroll > s->drawer_max_scroll) s->drawer_scroll = s->drawer_max_scroll;
    if (s->drawer_scroll < 0.0) s->drawer_scroll = 0.0;

    double row_w = (s->drawer_max_scroll > 0.5) ? (mw - 18.0) : (mw - 10.0);

    cairo_save(cr);
    cairo_rectangle(cr, mx + 2.0, body_y, mw - 4.0, body_h);
    cairo_clip(cr);

    double y = body_y - s->drawer_scroll;
    for (int i = 0; i < count; i++) {
        bool hot = (s->drawer_hov == i || s->drawer_kb == i);
        wl_draw_row_bg(card, cr, mx + 5.0, y, row_w, DRAWER_ROW, hot);
        double cy = y + DRAWER_ROW * 0.5;
        if (s->view == VIEW_PRESETS) {
            wl_draw_text_ellipsis(card, cr, s->presets[i], mx + 14.0, cy, row_w - 18.0, 11.5, hot,
                                  hot ? t->fg_bright : t->fg);
        } else {
            ProfMenuItem *pm = &s->pmenu[i];
            if (!pm->is_add) {
                EqProfile *pr = &s->profiles[pm->prof_idx];
                bool is_cur = (pm->prof_idx == s->cur);
                bool online = pw_client_node_online(&s->pw, pr->node_name);
                if (is_cur) wl_draw_dot(cr, mx + 15.0, cy, 2.7, t->fg_bright);
                wl_draw_text_ellipsis(card, cr, pr->label, mx + 27.0, cy, row_w - 88.0, 11.5, is_cur,
                                      (is_cur || hot) ? t->fg_bright : t->fg);
                wl_draw_text(card, cr, online ? "online" : "offline", mx + 5.0 + row_w - 10.0, cy, 10.0, false,
                             online ? t->fg : t->muted, WL_ALIGN_RIGHT);
            } else {
                char add_lbl[144];
                const char *dn = pm->sink.nick[0] ? pm->sink.nick : pm->sink.description;
                snprintf(add_lbl, sizeof(add_lbl), "+ Add %s", dn[0] ? dn : pm->sink.node_name);
                wl_draw_text_ellipsis(card, cr, add_lbl, mx + 27.0, cy, row_w - 32.0, 11.5, false,
                                      hot ? t->fg_bright : t->muted);
            }
        }
        y += DRAWER_ROW + 2.0;
    }

    cairo_restore(cr);
    wl_draw_scrollbar(card, cr, mx + mw - 6.0, body_y, body_h, s->drawer_scroll, s->drawer_max_scroll);
}

static void cb_draw(WlCard *card, cairo_t *cr, void *ud) {
    EqApp *s = (EqApp *)ud;
    const WlTheme *t = &card->theme;
    EqProfile *p = cur_prof(s);
    double x = PAD_X, w = card->card_w - 2.0 * PAD_X;
    double hy = PAD_TOP + HDR_H * 0.5 - 1.0;

    /* ---- Header (always stable; pickers float cleanly over EQ) ---- */
    double tw = wl_draw_text(card, cr, "Equalizer", x + 2.0, hy, 13.0, true, t->fg_bright, WL_ALIGN_LEFT);

    /* Quiet inline profile trigger (flat at rest, surface fill on hover/open) */
    s->prof_x = x + tw + 12.0;
    s->prof_y = hy - 11.0;
    s->prof_h = 22.0;
    const char *plbl = p ? p->label : "Global";
    wl_select_font(card, cr, 11.5, false);
    cairo_text_extents_t pext;
    cairo_text_extents(cr, plbl, &pext);
    s->prof_w = pext.x_advance + 28.0;
    if (s->prof_w > 260.0) s->prof_w = 260.0;

    if (s->hov_prof || s->view == VIEW_PROFILES) {
        wl_draw_row_bg(card, cr, s->prof_x, s->prof_y, s->prof_w, s->prof_h, true);
    }
    wl_draw_text_ellipsis(card, cr, plbl, s->prof_x + 8.0, hy,
                          s->prof_w - 24.0, 11.5, false,
                          (s->hov_prof || s->view == VIEW_PROFILES) ? t->fg_bright : t->fg);
    wl_draw_icon(card, cr, (s->view == VIEW_PROFILES) ? "󰅃" : "󰅀", s->prof_x + s->prof_w - 10.0, hy, 10.5, false, t->muted);

    /* Right header controls (right to left) */
    s->sw_x = x + w - 28.0; s->sw_y = hy - 7.5;
    wl_draw_switch(card, cr, s->sw_x, s->sw_y, p ? !p->st.bypassed : true, s->hov_sw);

    s->flat_x = s->sw_x - BTN_SZ - 8.0; s->flat_y = hy - BTN_SZ * 0.5;
    wl_draw_icon_btn(card, cr, "󰍴", s->flat_x, s->flat_y, BTN_SZ, 14.0, s->hov_flat, false);

    s->undo_x = s->flat_x - BTN_SZ - 2.0; s->undo_y = s->flat_y;
    wl_draw_icon_btn(card, cr, "󰕌", s->undo_x, s->undo_y, BTN_SZ, 13.0, s->hov_undo, false);

    s->preset_x = s->undo_x - BTN_SZ - 2.0; s->preset_y = s->flat_y;
    wl_draw_icon_btn(card, cr, "󰈙", s->preset_x, s->preset_y, BTN_SZ, 13.0,
                     s->hov_preset || s->view == VIEW_PRESETS, false);

    /* A/B pill */
    s->ab_w = 34.0; s->ab_h = 22.0;
    s->ab_x = s->preset_x - s->ab_w - 6.0; s->ab_y = hy - 11.0;
    if (s->ab_active || s->hov_ab) {
        wl_rounded_rect(cr, s->ab_x, s->ab_y, s->ab_w, s->ab_h, t->inner_radius);
        wl_set_color(cr, s->ab_active ? t->accent : t->surface_hover);
        cairo_fill(cr);
    }
    wl_draw_text(card, cr, "A/B", s->ab_x + s->ab_w * 0.5, hy, 11.0, s->ab_active,
                 s->ab_active ? t->accent_fg : (s->hov_ab ? t->fg_bright : t->muted), WL_ALIGN_CENTER);

    /* Always keep EQ curve and faders fixed in place; floating picker draws on top */
    draw_curve(card, cr, s);
    draw_faders(card, cr, s);
    draw_floating_menu(card, cr, s);
}

static bool hit(double cx, double cy, double x, double y, double w, double h) {
    return cx >= x && cx <= x + w && cy >= y && cy <= y + h;
}

static int band_from_x(const EqApp *s, double cx) {
    if (cx >= s->pre_col_x && cx < s->pre_col_x + s->pre_col_w) return BAND_PREAMP;
    if (cx < s->fader_x || cx >= s->fader_x + s->fader_w) return BAND_NONE;
    int b = (int)floor((cx - s->fader_x) / s->col_w);
    if (b < 0) b = 0;
    if (b >= NUM_BANDS) b = NUM_BANDS - 1;
    return b;
}

static void apply_fader_drag(EqApp *s, double cx, double cy, bool force) {
    EqProfile *p = cur_prof(s);
    if (!p) return;
    int b = s->drag_band;
    if (b == BAND_NONE) b = band_from_x(s, cx);
    else if (b >= 0) {
        int hb = band_from_x(s, cx);
        if (hb >= 0) b = hb;
    }
    if (b == BAND_NONE) return;
    s->drag_band = b;
    s->sel_band = b;

    double cy0 = (s->track_y0 + s->track_y1) * 0.5;
    double half_t = (s->track_y1 - s->track_y0) * 0.5;
    double frac = (cy0 - cy) / half_t;
    if (frac > 1.0) frac = 1.0;
    if (frac < -1.0) frac = -1.0;
    float db = roundf((float)(frac * FADER_DB) * 2.0f) / 2.0f; /* crisp 0.5 dB steps */

    if (b == BAND_PREAMP) {
        if (fabsf(p->st.preamp_db - db) > 0.01f) {
            cancel_ab(s);
            if (!s->undo_pushed_for_drag) { push_undo(s); s->undo_pushed_for_drag = true; }
            p->st.preamp_db = clampf(db, PREAMP_MIN, PREAMP_MAX);
            mark_preamp_dirty(s);
        }
    } else if (b >= 0 && b < NUM_BANDS) {
        if (fabsf(p->st.bands[b].gain - db) > 0.01f) {
            cancel_ab(s);
            if (!s->undo_pushed_for_drag) { push_undo(s); s->undo_pushed_for_drag = true; }
            p->st.bands[b].gain = clampf(db, GAIN_MIN, GAIN_MAX);
            mark_band_dirty(s, b);
        }
    }
    flush_pw(s, force);
}

static bool cb_motion(WlCard *card, double cx, double cy, void *ud) {
    EqApp *s = (EqApp *)ud;
    if (s->dragging && s->view == VIEW_MAIN) {
        apply_fader_drag(s, cx, cy, false);
        wl_card_redraw(card);
        return true;
    }

    int ob = s->hov_band, od = s->drawer_hov;
    bool o1 = s->hov_prof, o3 = s->hov_ab;
    bool o4 = s->hov_preset, o5 = s->hov_undo, o6 = s->hov_flat, o7 = s->hov_sw;

    s->hov_prof   = hit(cx, cy, s->prof_x, s->prof_y, s->prof_w, s->prof_h);
    s->hov_ab     = hit(cx, cy, s->ab_x, s->ab_y, s->ab_w, s->ab_h);
    s->hov_preset = hit(cx, cy, s->preset_x, s->preset_y, BTN_SZ, BTN_SZ);
    s->hov_undo   = hit(cx, cy, s->undo_x, s->undo_y, BTN_SZ, BTN_SZ);
    s->hov_flat   = hit(cx, cy, s->flat_x, s->flat_y, BTN_SZ, BTN_SZ);
    s->hov_sw     = hit(cx, cy, s->sw_x - 3, s->sw_y - 4, 34, 23);

    s->hov_band = BAND_NONE;
    s->drawer_hov = -1;
    if (s->view == VIEW_MAIN) {
        if (cy >= s->fader_y && cy <= s->fader_y + s->fader_h) {
            s->hov_band = band_from_x(s, cx);
        }
    } else if (!s->ask_save_preset) {
        double body_y = s->menu_y + 5.0;
        double body_h = s->menu_h - 10.0;
        if (cx >= s->menu_x && cx <= s->menu_x + s->menu_w && cy >= body_y && cy <= body_y + body_h) {
            int idx = (int)floor((cy - body_y + s->drawer_scroll) / (DRAWER_ROW + 2.0));
            int count = (s->view == VIEW_PRESETS) ? s->npresets : s->npmenu;
            if (idx >= 0 && idx < count) { s->drawer_hov = idx; s->drawer_kb = -1; }
        }
    }

    if (ob != s->hov_band || od != s->drawer_hov || o1 != s->hov_prof ||
        o3 != s->hov_ab || o4 != s->hov_preset || o5 != s->hov_undo || o6 != s->hov_flat || o7 != s->hov_sw) {
        wl_card_redraw(card);
    }
    return s->hov_band != BAND_NONE || s->drawer_hov >= 0 || s->hov_prof ||
           s->hov_ab || s->hov_preset || s->hov_undo || s->hov_flat || s->hov_sw;
}

static void activate_drawer(WlCard *card, EqApp *s, int idx) {
    if (s->view == VIEW_PRESETS) {
        if (idx < 0 || idx >= s->npresets) return;
        EqProfile *p = cur_prof(s);
        if (!p) return;
        if (idx == 0) {
            s->ask_save_preset = true;
            s->save_name[0] = '\0';
            s->save_len = 0;
            wl_card_redraw(card);
            return;
        }
        if (idx == 1) {
            reset_flat(s);
        } else {
            char path[640];
            snprintf(path, sizeof(path), "%s/%s.txt", s->presets_dir, s->presets[idx]);
            EqState tmp = p->st;
            if (load_apo_preset(path, &tmp)) {
                cancel_ab(s);
                push_undo(s);
                tmp.bypassed = p->st.bypassed;
                p->st = tmp;
                mark_all_dirty(s);
                flush_pw(s, true);
            }
        }
        s->view = VIEW_MAIN;
        wl_card_redraw(card);
    } else if (s->view == VIEW_PROFILES) {
        if (idx < 0 || idx >= s->npmenu) return;
        ProfMenuItem *pm = &s->pmenu[idx];
        cancel_ab(s);
        if (!pm->is_add) {
            s->cur = pm->prof_idx;
            s->nundo = 0;
        } else {
            HwSink copy = pm->sink;
            add_profile_for_sink(s, &copy);
        }
        s->view = VIEW_MAIN;
        wl_card_redraw(card);
    }
}

static void cb_click(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    EqApp *s = (EqApp *)ud;
    if (btn == BTN_MIDDLE && s->view == VIEW_MAIN && s->hov_band != BAND_NONE) {
        EqProfile *p = cur_prof(s);
        if (p) {
            cancel_ab(s);
            push_undo(s);
            if (s->hov_band == BAND_PREAMP) {
                p->st.preamp_db = 0.0f;
                mark_preamp_dirty(s);
            } else if (s->hov_band >= 0 && s->hov_band < NUM_BANDS) {
                p->st.bands[s->hov_band].gain = 0.0f;
                mark_band_dirty(s, s->hov_band);
            }
            flush_pw(s, true);
            wl_card_redraw(card);
        }
        return;
    }
    if (btn == BTN_RIGHT && s->view == VIEW_MAIN && s->hov_band == BAND_PREAMP) {
        auto_preamp(s);
        wl_card_redraw(card);
        return;
    }
    if (btn != BTN_LEFT) return;

    /* If a floating menu is open, handle menu clicks or dismiss on outside click */
    if (s->view != VIEW_MAIN) {
        if (s->hov_prof && s->view == VIEW_PROFILES) { s->view = VIEW_MAIN; wl_card_redraw(card); return; }
        if (s->hov_preset && s->view == VIEW_PRESETS) { s->view = VIEW_MAIN; s->ask_save_preset = false; wl_card_redraw(card); return; }
        if (s->hov_prof) { build_profile_menu(s); s->view = VIEW_PROFILES; s->ask_save_preset = false; s->drawer_kb = s->cur; s->drawer_scroll = 0; wl_card_redraw(card); return; }
        if (s->hov_preset) { scan_presets(s); s->view = VIEW_PRESETS; s->ask_save_preset = false; s->drawer_kb = 0; s->drawer_scroll = 0; wl_card_redraw(card); return; }
        if (hit(cx, cy, s->menu_x, s->menu_y, s->menu_w, s->menu_h)) {
            if (!s->ask_save_preset && s->drawer_hov >= 0) activate_drawer(card, s, s->drawer_hov);
            return;
        }
        /* Click outside floating overlay dismisses it cleanly */
        s->view = VIEW_MAIN;
        s->ask_save_preset = false;
        wl_card_redraw(card);
        return;
    }

    if (s->hov_sw)     { toggle_bypass(s); wl_card_redraw(card); return; }
    if (s->hov_flat)   { reset_flat(s); s->view = VIEW_MAIN; wl_card_redraw(card); return; }
    if (s->hov_undo)   { do_undo(s); wl_card_redraw(card); return; }
    if (s->hov_ab)     { toggle_ab(s); wl_card_redraw(card); return; }
    if (s->hov_preset) {
        scan_presets(s); s->view = VIEW_PRESETS; s->ask_save_preset = false; s->drawer_kb = 0; s->drawer_scroll = 0;
        wl_card_redraw(card);
        return;
    }
    if (s->hov_prof) {
        build_profile_menu(s); s->view = VIEW_PROFILES; s->ask_save_preset = false; s->drawer_kb = s->cur; s->drawer_scroll = 0;
        wl_card_redraw(card);
        return;
    }

    if (s->hov_band != BAND_NONE) {
        s->dragging = true;
        s->drag_band = s->hov_band;
        s->undo_pushed_for_drag = false;
        apply_fader_drag(s, cx, cy, true);
        wl_card_redraw(card);
    }
}

static void cb_release(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    (void)btn;
    EqApp *s = (EqApp *)ud;
    if (s->dragging) {
        apply_fader_drag(s, cx, cy, true);
        s->dragging = false;
        s->drag_band = BAND_NONE;
        s->undo_pushed_for_drag = false;
        wl_card_redraw(card);
    }
}

static void cb_scroll(WlCard *card, double cx, double cy, double dy, void *ud) {
    (void)cx; (void)cy;
    EqApp *s = (EqApp *)ud;
    if (s->view != VIEW_MAIN) {
        s->drawer_scroll += dy * 2.5;
        if (s->drawer_scroll < 0.0) s->drawer_scroll = 0.0;
        if (s->drawer_scroll > s->drawer_max_scroll) s->drawer_scroll = s->drawer_max_scroll;
        wl_card_redraw(card);
        return;
    }

    EqProfile *p = cur_prof(s);
    if (!p) return;
    float step = (dy < 0) ? 0.5f : -0.5f;
    int b = (s->hov_band != BAND_NONE) ? s->hov_band : s->sel_band;
    if (b == BAND_PREAMP) {
        cancel_ab(s);
        push_undo(s);
        p->st.preamp_db = clampf(p->st.preamp_db + step, PREAMP_MIN, PREAMP_MAX);
        mark_preamp_dirty(s);
        flush_pw(s, true);
        wl_card_redraw(card);
    } else if (b >= 0 && b < NUM_BANDS) {
        cancel_ab(s);
        push_undo(s);
        p->st.bands[b].gain = clampf(p->st.bands[b].gain + step, GAIN_MIN, GAIN_MAX);
        mark_band_dirty(s, b);
        flush_pw(s, true);
        wl_card_redraw(card);
    }
}

static void cb_key(WlCard *card, xkb_keysym_t sym, const char *utf8, bool ctrl, bool shift, void *ud) {
    (void)utf8;
    EqApp *s = (EqApp *)ud;
    if (s->view != VIEW_MAIN) {
        if (s->view == VIEW_PRESETS && s->ask_save_preset) {
            if (sym == XKB_KEY_Escape) {
                s->ask_save_preset = false; wl_card_redraw(card);
            } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
                EqProfile *cp = cur_prof(s);
                if (cp && s->save_len > 0) {
                    ensure_dir(s->presets_dir);
                    char path[640];
                    snprintf(path, sizeof(path), "%s/%s.txt", s->presets_dir, s->save_name);
                    save_apo_preset(path, &cp->st);
                }
                s->ask_save_preset = false; s->view = VIEW_MAIN; wl_card_redraw(card);
            } else if (sym == XKB_KEY_BackSpace) {
                if (s->save_len > 0) { s->save_name[--s->save_len] = '\0'; wl_card_redraw(card); }
            } else if (!ctrl && utf8[0] && (unsigned char)utf8[0] >= 0x20 && (unsigned char)utf8[0] <= 0x7e &&
                       utf8[0] != '/' && s->save_len + 1 < sizeof(s->save_name)) {
                s->save_name[s->save_len++] = utf8[0];
                s->save_name[s->save_len] = '\0';
                wl_card_redraw(card);
            }
            return;
        }
        int count = (s->view == VIEW_PRESETS) ? s->npresets : s->npmenu;
        if (sym == XKB_KEY_Escape || sym == XKB_KEY_q) {
            s->view = VIEW_MAIN;
            wl_card_redraw(card);
        } else if (sym == XKB_KEY_Down || sym == XKB_KEY_j) {
            if (count > 0) { s->drawer_kb = (s->drawer_kb + 1) % count; s->drawer_hov = -1; wl_card_redraw(card); }
        } else if (sym == XKB_KEY_Up || sym == XKB_KEY_k) {
            if (count > 0) { s->drawer_kb = (s->drawer_kb <= 0) ? (count - 1) : (s->drawer_kb - 1); s->drawer_hov = -1; wl_card_redraw(card); }
        } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter || sym == XKB_KEY_space) {
            if (s->drawer_kb >= 0) activate_drawer(card, s, s->drawer_kb);
        }
        return;
    }

    EqProfile *p = cur_prof(s);
    float step = shift ? 0.1f : 0.5f;
    switch (sym) {
        case XKB_KEY_Escape:
        case XKB_KEY_q:
            wl_card_quit(card);
            return;
        case XKB_KEY_Left:
        case XKB_KEY_h:
            if (s->sel_band == BAND_NONE) s->sel_band = 10;
            else if (s->sel_band > BAND_PREAMP) s->sel_band--;
            wl_card_redraw(card);
            return;
        case XKB_KEY_Right:
        case XKB_KEY_l:
            if (s->sel_band == BAND_NONE) s->sel_band = 10;
            else if (s->sel_band + 1 < NUM_BANDS) s->sel_band++;
            wl_card_redraw(card);
            return;
        case XKB_KEY_Up:
        case XKB_KEY_k:
            if (p) {
                if (s->sel_band == BAND_NONE) s->sel_band = 10;
                cancel_ab(s); push_undo(s);
                if (s->sel_band == BAND_PREAMP) {
                    p->st.preamp_db = clampf(p->st.preamp_db + step, PREAMP_MIN, PREAMP_MAX);
                    mark_preamp_dirty(s);
                } else {
                    if (ctrl) p->st.bands[s->sel_band].q = clampf(p->st.bands[s->sel_band].q + 0.25f, Q_MIN, Q_MAX);
                    else p->st.bands[s->sel_band].gain = clampf(p->st.bands[s->sel_band].gain + step, GAIN_MIN, GAIN_MAX);
                    mark_band_dirty(s, s->sel_band);
                }
                flush_pw(s, true); wl_card_redraw(card);
            }
            return;
        case XKB_KEY_Down:
        case XKB_KEY_j:
            if (p) {
                if (s->sel_band == BAND_NONE) s->sel_band = 10;
                cancel_ab(s); push_undo(s);
                if (s->sel_band == BAND_PREAMP) {
                    p->st.preamp_db = clampf(p->st.preamp_db - step, PREAMP_MIN, PREAMP_MAX);
                    mark_preamp_dirty(s);
                } else {
                    if (ctrl) p->st.bands[s->sel_band].q = clampf(p->st.bands[s->sel_band].q - 0.25f, Q_MIN, Q_MAX);
                    else p->st.bands[s->sel_band].gain = clampf(p->st.bands[s->sel_band].gain - step, GAIN_MIN, GAIN_MAX);
                    mark_band_dirty(s, s->sel_band);
                }
                flush_pw(s, true); wl_card_redraw(card);
            }
            return;
        case XKB_KEY_bracketleft:
            if (p && s->sel_band >= 0) {
                cancel_ab(s); push_undo(s);
                p->st.bands[s->sel_band].freq = clampf(p->st.bands[s->sel_band].freq * 0.95f, FREQ_MIN, FREQ_MAX);
                mark_band_dirty(s, s->sel_band); flush_pw(s, true); wl_card_redraw(card);
            }
            return;
        case XKB_KEY_bracketright:
            if (p && s->sel_band >= 0) {
                cancel_ab(s); push_undo(s);
                p->st.bands[s->sel_band].freq = clampf(p->st.bands[s->sel_band].freq * 1.05f, FREQ_MIN, FREQ_MAX);
                mark_band_dirty(s, s->sel_band); flush_pw(s, true); wl_card_redraw(card);
            }
            return;
        case XKB_KEY_0:
            if (p && s->sel_band != BAND_NONE) {
                cancel_ab(s); push_undo(s);
                if (s->sel_band == BAND_PREAMP) { p->st.preamp_db = 0.0f; mark_preamp_dirty(s); }
                else { p->st.bands[s->sel_band].gain = 0.0f; mark_band_dirty(s, s->sel_band); }
                flush_pw(s, true); wl_card_redraw(card);
            }
            return;
        case XKB_KEY_a: auto_preamp(s); wl_card_redraw(card); return;
        case XKB_KEY_b: toggle_bypass(s); wl_card_redraw(card); return;
        case XKB_KEY_x: toggle_ab(s); wl_card_redraw(card); return;
        case XKB_KEY_u: do_undo(s); wl_card_redraw(card); return;
        case XKB_KEY_r: reset_flat(s); wl_card_redraw(card); return;
        case XKB_KEY_p:
            scan_presets(s); s->view = VIEW_PRESETS; s->drawer_kb = 0; s->drawer_scroll = 0;
            wl_card_redraw(card);
            return;
        case XKB_KEY_Tab:
            build_profile_menu(s); s->view = VIEW_PROFILES; s->drawer_kb = s->cur; s->drawer_scroll = 0;
            wl_card_redraw(card);
            return;
        case XKB_KEY_s:
            if (ctrl || !ctrl) {
                cancel_ab(s);
                save_conf_profiles(s->conf_path, s->profiles, s->nprof);
                s->need_conf_save = false;
                for (int i = 0; i < s->nprof; i++) {
                    s->profiles[i].saved_st = s->profiles[i].st;
                    s->profiles[i].dirty_save = false;
                }
            }
            return;
        default:
            break;
    }
}

static void cb_before_loop(WlCard *card, void *ud) {
    EqApp *s = (EqApp *)ud;
    get_conf_path(s->conf_path, sizeof(s->conf_path));
    get_presets_dir(s->presets_dir, sizeof(s->presets_dir));
    s->nprof = load_conf_profiles(s->conf_path, s->profiles, MAX_PROFILES);
    if (s->nprof <= 0) {
        s->nprof = 1;
        memset(&s->profiles[0], 0, sizeof(EqProfile));
        snprintf(s->profiles[0].label, sizeof(s->profiles[0].label), "Global");
        profile_finalize_identity(&s->profiles[0]);
        init_flat_state(&s->profiles[0].st);
        s->profiles[0].saved_st = s->profiles[0].st;
    }

    if (pw_client_connect(&s->pw)) {
        sync_profiles_with_live(s->profiles, &s->nprof, &s->pw);
        s->cur = find_profile_for_active_sink(s->profiles, s->nprof, &s->pw);
    }

    s->curve_x = PAD_X;
    s->curve_y = PAD_TOP + HDR_H + 8.0;
    s->curve_w = EQ_W - 2.0 * PAD_X;
    s->curve_h = CURVE_H;

    s->pre_col_x = PAD_X;
    s->pre_col_w = PRE_COL_W;
    s->pre_sep_x = s->pre_col_x + s->pre_col_w + PRE_SEP_GAP * 0.5;

    s->fader_x = s->pre_col_x + s->pre_col_w + PRE_SEP_GAP;
    s->fader_y = s->curve_y + s->curve_h + FADER_TOP_G;
    s->fader_w = EQ_W - PAD_X - s->fader_x;
    s->fader_h = EQ_H - s->fader_y - PAD_BOT;
    s->col_w   = s->fader_w / (double)NUM_BANDS;
    s->track_y0 = s->fader_y + 10.0;
    s->track_y1 = s->fader_y + s->fader_h - 28.0;

    if (s->view == VIEW_PROFILES) build_profile_menu(s);
    else if (s->view == VIEW_PRESETS) scan_presets(s);

    wl_card_set_size(card, EQ_W, EQ_H);
}

int main(int argc, char **argv) {
    double t0 = wl_now_ms();
    bool bench = false;
    EqView init_view = VIEW_MAIN;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--bench") == 0) bench = true;
        else if (strcmp(argv[i], "--profiles") == 0) init_view = VIEW_PROFILES;
        else if (strcmp(argv[i], "--presets") == 0) init_view = VIEW_PRESETS;
    }

    pw_init(&argc, &argv);

    EqApp s;
    memset(&s, 0, sizeof(s));
    s.view = init_view;
    s.sel_band = BAND_NONE;
    s.hov_band = BAND_NONE;
    s.drag_band = BAND_NONE;
    s.drawer_hov = -1;
    s.drawer_kb = -1;

    WlCard card;
    memset(&card, 0, sizeof(card));
    card.app_name   = "eqpick";
    card.mode_tag   = "modal";
    card.anchor     = WL_ANCHOR_CENTER;
    card.card_w     = EQ_W;
    card.card_h     = EQ_H;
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

    int rc = wl_card_run(&card);

    /* Restore A/B if closed during compare, flush pending DSP, auto-save dirty config */
    cancel_ab(&s);
    flush_pw(&s, true);
    if (s.need_conf_save && !bench) {
        save_conf_profiles(s.conf_path, s.profiles, s.nprof);
    }
    pw_client_disconnect(&s.pw);
    pw_deinit();
    return rc;
}
