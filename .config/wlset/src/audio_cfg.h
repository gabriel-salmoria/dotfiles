#ifndef WLSET_AUDIO_CFG_H
#define WLSET_AUDIO_CFG_H

#include <stdbool.h>
#include <stddef.h>

#define MAX_AUDIO_NODES   16
#define MAX_AUDIO_CARDS   8
#define MAX_CARD_PROFS    12
#define MAX_AUDIO_STREAMS 16
#define MAX_SAVED_ROUTES  16

typedef struct {
    int idx;
    char pw_name[128];
    char label[96];
    int vol_pct;
    bool muted;
    bool is_active;
    bool is_saved_default;
} AudioDev;

typedef struct {
    char name[128];
    char label[96];
    char active_prof[64];
    char active_prof_label[64];
    char prof_names[MAX_CARD_PROFS][64];
    char prof_labels[MAX_CARD_PROFS][64];
    int n_profs;
    bool is_bt;
} AudioCardInfo;

typedef struct {
    int input_idx;
    int node_id;
    char app_name[64];
    char app_key[64];
    int vol_pct;
    bool muted;
    int sink_idx;
    bool pinned;
} AudioAppStream;

typedef struct {
    char app_key[64];
    char sink_pw[128];
    char sink_label[96];
} SavedAppRoute;

typedef struct {
    bool loaded;
    AudioDev sinks[MAX_AUDIO_NODES];
    int n_sinks;
    int cur_sink_idx;

    AudioDev sources[MAX_AUDIO_NODES];
    int n_sources;
    int cur_src_idx;

    AudioCardInfo cards[MAX_AUDIO_CARDS];
    int n_cards;

    AudioAppStream streams[MAX_AUDIO_STREAMS];
    int n_streams;

    SavedAppRoute saved_routes[MAX_SAVED_ROUTES];
    int n_saved_routes;
} AudioCfgState;

void audio_cfg_refresh(AudioCfgState *as);

void audio_set_sink_vol(AudioCfgState *as, int vol_pct);
void audio_toggle_sink_mute(AudioCfgState *as);
void audio_select_sink(AudioCfgState *as, int arr_idx);
void audio_pin_default_sink(AudioCfgState *as, int arr_idx);

void audio_set_src_vol(AudioCfgState *as, int vol_pct);
void audio_toggle_src_mute(AudioCfgState *as);
void audio_select_src(AudioCfgState *as, int arr_idx);
void audio_pin_default_src(AudioCfgState *as, int arr_idx);

void audio_set_card_profile(AudioCfgState *as, int card_idx, int prof_idx);
void audio_set_stream_vol(AudioCfgState *as, int stream_idx, int vol_pct);
void audio_set_stream_route(AudioCfgState *as, int stream_idx, int sink_arr_idx); /* -1 = Default */
void audio_clear_saved_route(AudioCfgState *as, int route_idx);

#endif
