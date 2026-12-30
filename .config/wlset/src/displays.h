#ifndef WLSET_DISPLAYS_H
#define WLSET_DISPLAYS_H

#include <stdbool.h>
#include <stddef.h>

#define MAX_OUTPUTS        8
#define MAX_MODES          64
#define MAX_KANSHI_PROFS   16

typedef struct {
    int width;
    int height;
    double refresh;
    bool preferred;
    bool current;
} OutputMode;

typedef struct {
    char name[32];
    char make[64];
    char model[64];
    char description[128];
    bool enabled;
    int pos_x;
    int pos_y;
    double scale;
    int transform;     /* 0=normal, 1=90, 2=180, 3=270 */
    bool adaptive_sync;
    OutputMode modes[MAX_MODES];
    int n_modes;
    int cur_mode_idx;
} DisplayOut;

typedef struct {
    char name[48];
    char summary[96];
    bool active;
} KanshiProfile;

typedef struct {
    DisplayOut live[MAX_OUTPUTS];
    DisplayOut draft[MAX_OUTPUTS];
    DisplayOut backup[MAX_OUTPUTS];
    int n_outputs;
    int selected_idx;
    bool dirty;

    /* 10-second revert safety guard */
    bool confirm_pending;
    int confirm_sec_left;

    KanshiProfile kanshi[MAX_KANSHI_PROFS];
    int n_kanshi;
} DisplayState;

void displays_init(DisplayState *ds);
bool displays_reload(DisplayState *ds);
void displays_discard_draft(DisplayState *ds);

/* Logical size accounting for scale + transform */
void display_logical_size(const DisplayOut *o, int *out_w, int *out_h);
void displays_virtual_bounds(const DisplayOut *arr, int n, int *min_x, int *min_y, int *max_x, int *max_y);
void displays_normalize_origin(DisplayOut *arr, int n);
void displays_snap_output(DisplayOut *arr, int n, int idx);

/* Quick multi-monitor presets */
void displays_preset_extend(DisplayState *ds);
void displays_preset_mirror(DisplayState *ds);
void displays_preset_external_only(DisplayState *ds);
void displays_preset_laptop_only(DisplayState *ds);

/* Direct scale shortcut (e.g. from Overview) & kanshi switch */
bool displays_set_primary_scale_now(DisplayState *ds, double scale);
bool displays_switch_kanshi_profile(DisplayState *ds, int idx);

/* Apply draft via wlr-randr with 10s safety revert */
bool displays_apply_draft(DisplayState *ds);
void displays_confirm_keep(DisplayState *ds);
bool displays_revert_backup(DisplayState *ds);

/* Unique resolutions & refresh rates for selected monitor pickers */
int display_unique_resolutions(const DisplayOut *o, int *ws, int *hs, int max_n);
int display_refresh_rates_for_res(const DisplayOut *o, int w, int h, int *mode_idxs, int max_n);

#endif
