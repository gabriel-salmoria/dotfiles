#ifndef WLSET_EQ_CTRL_H
#define WLSET_EQ_CTRL_H

#include <stdbool.h>
#include <stddef.h>

#define WLSET_EQ_BANDS   20
#define WLSET_EQ_PROFS   16
#define WLSET_EQ_PRESETS 128

typedef struct EqCtrl EqCtrl;

typedef struct {
    char label[96];
    char node_name[128];
    bool bypassed;
    bool is_active_sink;
    bool online;
    float preamp_db;
    float freqs[WLSET_EQ_BANDS];
    float qs[WLSET_EQ_BANDS];
    float gains[WLSET_EQ_BANDS];
} EqProfView;

EqCtrl *eq_ctrl_create(void);
void    eq_ctrl_destroy(EqCtrl *ec);

/* Lazily connects libpipewire-0.3 on first visit to Equalizer (0 overhead before visit) */
void eq_ctrl_ensure_ready(EqCtrl *ec);
void eq_ctrl_refresh(EqCtrl *ec);
bool eq_ctrl_is_ready(const EqCtrl *ec);

int  eq_ctrl_prof_count(const EqCtrl *ec);
int  eq_ctrl_cur_idx(const EqCtrl *ec);
void eq_ctrl_select_prof(EqCtrl *ec, int idx);
bool eq_ctrl_get_view(const EqCtrl *ec, int idx, EqProfView *out);

/* Add-profile candidates (connected sinks without a dedicated EQ profile yet) */
int         eq_ctrl_addable_sink_count(const EqCtrl *ec);
const char *eq_ctrl_addable_sink_label(const EqCtrl *ec, int add_idx);
void        eq_ctrl_add_profile_for_sink(EqCtrl *ec, int add_idx);

/* Presets (Flat + PipeWire eq-presets .txt files) */
int         eq_ctrl_preset_count(const EqCtrl *ec);
const char *eq_ctrl_preset_name(const EqCtrl *ec, int idx);
void        eq_ctrl_apply_preset(EqCtrl *ec, int idx);

/* Live interactive mutations (throttled PipeWire push during drag; saves 10-eq.conf on commit) */
void eq_ctrl_begin_drag(EqCtrl *ec);
void eq_ctrl_set_band_gain(EqCtrl *ec, int band, float gain_db, bool commit);
void eq_ctrl_nudge_band(EqCtrl *ec, int band, float delta_db);
void eq_ctrl_set_preamp(EqCtrl *ec, float db, bool commit);
void eq_ctrl_nudge_preamp(EqCtrl *ec, float delta_db);
void eq_ctrl_end_drag(EqCtrl *ec);

void eq_ctrl_toggle_bypass(EqCtrl *ec);
void eq_ctrl_auto_preamp(EqCtrl *ec);
void eq_ctrl_reset_flat(EqCtrl *ec);
void eq_ctrl_undo(EqCtrl *ec);
bool eq_ctrl_can_undo(const EqCtrl *ec);
void eq_ctrl_toggle_ab(EqCtrl *ec);
bool eq_ctrl_is_ab(const EqCtrl *ec);

/* Exact combined RBJ biquad curve (out_db[0..n-1] across 20Hz..20kHz log scale) */
void eq_ctrl_eval_curve(const EqCtrl *ec, int prof_idx, double *out_db, int n);

#endif
