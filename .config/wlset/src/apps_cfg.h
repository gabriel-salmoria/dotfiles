#ifndef WLSET_APPS_CFG_H
#define WLSET_APPS_CFG_H

#include <stdbool.h>
#include <stddef.h>

#define MAX_DEFAULT_CATS    8
#define MAX_CAT_CANDIDATES  24
#define MAX_AUTOSTART_ITEMS 32
#define MAX_USER_UNITS      12

typedef struct {
    char desktop_id[96];
    char name[64];
} AppCandidate;

typedef struct {
    const char *label;
    const char *primary_mime; /* NULL for Terminal (xdg-terminals.list) */
    char cur_desktop[96];
    char cur_name[64];
    AppCandidate cands[MAX_CAT_CANDIDATES];
    int n_cands;
} DefaultAppCat;

typedef struct {
    int line_no;
    char label[64];
    char cmd[256];
    bool enabled;
} AutostartEntry;

typedef struct {
    char unit[64];
    char label[64];
    bool enabled;
    bool active;
} UserUnitEntry;

typedef struct {
    bool loaded;
    DefaultAppCat cats[MAX_DEFAULT_CATS];
    int n_cats;

    AutostartEntry autostart[MAX_AUTOSTART_ITEMS];
    int n_autostart;

    UserUnitEntry units[MAX_USER_UNITS];
    int n_units;
} AppsState;

void apps_state_load(AppsState *as);
void apps_reload_autostart(AppsState *as);
bool apps_set_default(AppsState *as, int cat_idx, int cand_idx);
bool apps_toggle_autostart(AppsState *as, int idx);
bool apps_toggle_unit(AppsState *as, int idx);

#endif
