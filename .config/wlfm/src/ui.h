#ifndef WLFM_UI_H
#define WLFM_UI_H

#include "fs.h"
#include "icons.h"
#include "mime.h"
#include "ops.h"
#include "places.h"
#include "render.h"
#include "thumbs.h"
#include "udisks.h"
#include "wl_win.h"
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>

#define MAX_CHOOSER_FILTERS 16

typedef enum {
    CHOOSER_NONE = 0,
    CHOOSER_OPEN,
    CHOOSER_OPEN_MULTI,
    CHOOSER_OPEN_DIR,
    CHOOSER_SAVE,
} ChooserMode;

typedef struct {
    char label[96];
    char patterns[512]; /* semicolon-separated globs/mimes, e.g. "*.png;*.jpg;image/..." */
} ChooserFilter;

typedef struct {
    ChooserMode mode;
    char title[128];
    char accept_label[64];
    char init_name[NAME_MAX + 1];
    ChooserFilter filters[MAX_CHOOSER_FILTERS];
    int filter_count;
    int active_filter;
} ChooserConfig;

typedef struct AppUI AppUI;

AppUI *ui_create(const char *start_dir);
AppUI *ui_create_ex(const char *start_dir, const ChooserConfig *chooser);
AppUI *ui_create_archive(const char *archive_path);
void ui_destroy(AppUI *ui);
void ui_attach_window(AppUI *ui, WlWin *win);
bool ui_is_archive_window(const AppUI *ui);

/* Chooser outcome after window closes (returns count of accepted paths, 0 if cancelled). */
int ui_get_chooser_results(const AppUI *ui, char ***paths_out);

/* Event loop fd hooks */
int ui_get_inotify_fd(const AppUI *ui);
int ui_get_udisks_fd(const AppUI *ui);
int ui_get_ops_fd(const AppUI *ui);
int ui_get_thumbs_fd(const AppUI *ui);
int ui_get_anim_fd(const AppUI *ui);
int ui_get_picker_fd(const AppUI *ui);

void ui_on_inotify(AppUI *ui);
void ui_on_udisks(AppUI *ui);
void ui_on_ops(AppUI *ui);
void ui_on_thumbs(AppUI *ui);
void ui_on_anim_tick(AppUI *ui);
void ui_on_picker(AppUI *ui);
void ui_open_properties(AppUI *ui);

/* Wayland window callbacks */
WlWinCallbacks ui_window_callbacks(void);

/* Deterministic offscreen render of actual production UI for Gate A/B visual inspection.
 * mode_str: "grid", "list", "menu", "props", "apps", "hidden", "settings", "symlinks",
 *           "archive", "typeahead", "chooser-open", "chooser-save" */
bool ui_render_offscreen_png(AppUI *ui, int lw, int lh, double scale,
                             const char *mode_str, const char *out_png);

#endif
