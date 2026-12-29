#define _GNU_SOURCE
#include "arc.h"
#include "ui.h"
#include "textedit.h"
#include "trash.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#define MAX_TABS      12
#define MAX_HIST      64
#define HEADER_H      42.0
#define TABBAR_H      34.0
#define ARCBAR_H      34.0
#define COLHDR_H      29.0
#define FOOT_H        34.0
#define CHOOSER_BAR_H 46.0
#define SIDEBAR_MIN   148.0
#define SIDEBAR_MAX   320.0
#define ROW_H         30.0
#define ROW_STEP      32.0

typedef enum {
    OVERLAY_NONE = 0,
    OVERLAY_SORT,
    OVERLAY_CTX,
    OVERLAY_PROPS,
    OVERLAY_APP_CHOOSER,
    OVERLAY_CHOOSER_FILTER,
    OVERLAY_SETTINGS,
    OVERLAY_NEW_FOLDER,
    OVERLAY_NEW_FILE,
    OVERLAY_LUKS_PASS,
    OVERLAY_ARC_PASS,
    OVERLAY_CONFIRM_DELETE,
    OVERLAY_CONFIRM_EMPTY_TRASH,
    OVERLAY_CONFIRM_CLOSE,
    OVERLAY_CONFIRM_OVERWRITE,
    OVERLAY_CONFLICT,
} OverlayKind;

typedef enum {
    CTX_ACT_OPEN = 1,
    CTX_ACT_OPEN_TAB,
    CTX_ACT_OPEN_WITH_SUB,
    CTX_ACT_OPEN_WITH_OTHER,
    CTX_ACT_GO_TARGET,
    CTX_ACT_CUT,
    CTX_ACT_COPY,
    CTX_ACT_PASTE,
    CTX_ACT_RENAME,
    CTX_ACT_NEW_FOLDER,
    CTX_ACT_NEW_FILE,
    CTX_ACT_EXTRACT,
    CTX_ACT_ARC_EXTRACT_SEL,
    CTX_ACT_ARC_EXTRACT_ALL,
    CTX_ACT_ARC_ADD,
    CTX_ACT_ARC_DELETE,
    CTX_ACT_COMPRESS_ZIP,
    CTX_ACT_COMPRESS_TARZST,
    CTX_ACT_TRASH,
    CTX_ACT_DELETE_PERM,
    CTX_ACT_RESTORE,
    CTX_ACT_EMPTY_TRASH,
    CTX_ACT_PIN_PLACE,
    CTX_ACT_UNPIN_PLACE,
    CTX_ACT_COPY_PATH,
    CTX_ACT_SEND_PHONE,
    CTX_ACT_OPEN_TERM,
    CTX_ACT_PROPS,
} CtxAction;

typedef struct {
    char label[64];
    char key_hint[16];
    CtxAction action;
    bool sep_after;
    bool danger;
    bool has_sub;
} MenuItem;

typedef struct {
    DirList dl;
    ArcArchive *arc;
    char arc_subpath[PATH_MAX];
    char arc_pass[256];
    char arc_parent_dir[PATH_MAX];
    char hist[MAX_HIST][PATH_MAX];
    int hist_count;
    int hist_pos;
    double scroll_y;
    double target_scroll_y;
    int focus_idx;
    int anchor_idx;
} Tab;

typedef struct {
    bool is_multi;
    int multi_files;
    int multi_dirs;
    char name[NAME_MAX + 1];
    char full_path[PATH_MAX];
    char mime[96];
    char default_app[128];
    char perms[32];
    char created_str[48];
    char mod_str[48];
    char accessed_str[48];
    char link_target[PATH_MAX];
    bool is_dir;
    bool is_symlink;
    bool is_archive_entry;
    bool scanning;
    uint64_t base_bytes;
    uint64_t base_disk_bytes;
    uint64_t bytes;
    uint64_t disk_bytes;
    int sub_files;
    int sub_dirs;
    FsVolumeInfo vol;
    double openwith_y;
    double target_y;
} PropsInfo;

typedef struct {
    double x, y, w, h;
    bool visible;
    int id; /* 1=Extract All, 2=Extract Selected, 3=Add Files, 4=Delete */
} ArcBtnRect;

struct AppUI {
    WlWin *win;
    Renderer r;
    IconCache *icons;
    MimeDB *mime;
    PlaceList places;
    UdisksClient *udisks;
    OpsManager *ops;
    ThumbPool *thumbs;
    FsWatcher watcher;

    /* Chooser / standalone Archive window mode */
    ChooserConfig chooser;
    bool is_chooser;
    bool is_archive_win;
    TextEdit save_te;
    bool save_te_focused;
    char **chooser_res;
    int chooser_res_count;
    char chooser_last_dir[PATH_MAX];
    char pending_save_path[PATH_MAX];

    /* Persistent user preferences */
    bool pref_startup_last;
    bool pref_single_click;
    bool pref_arc_browse;
    bool pref_confirm_delete;
    char last_dir[PATH_MAX];
    uint64_t cache_bytes;
    int cache_files;
    double set_seg_x0[6][5];
    double set_seg_x1[6][5];

    int anim_fd;
    bool anim_armed;
    double inotify_due_ms;

    int win_w, win_h;
    double scale;
    double sidebar_w;
    double sidebar_scroll_y;
    bool list_mode;
    int grid_icon_sz; /* 64, 80, 96, 112, 128 */
    int list_icon_sz; /* 18, 24, 32, 40 */

    Tab tabs[MAX_TABS];
    int tab_count;
    int active_tab;

    /* Pointer & hover state */
    double mx, my;
    int hover_item;
    int hover_place;
    int hover_dev;
    bool hover_dev_eject;
    int hover_hdr_btn; /* 0=none,1=back,2=fwd,3=up,4=sort,5=grid,6=list,7=settings,8=chooser_mkdir */
    int hover_arc_btn; /* 0=none, 1..4 */
    ArcBtnRect arc_btns[4];
    int hover_crumb;
    int hover_tab;
    bool hover_tab_close;
    bool hover_tab_add;
    bool hover_split;

    /* Drag / marquee / resize / scrollbar */
    bool resizing_sidebar;
    bool dragging_sb;
    double sb_drag_offset;
    bool mouse_down_vp;
    double down_x, down_y;
    int down_item;
    bool marquee_active;
    bool dnd_started;
    bool dnd_hovering;
    double dnd_hx, dnd_hy;

    /* Inline TextEdit inputs */
    bool editing_path;
    TextEdit path_te;
    bool filter_active;
    bool filter_recursive;
    TextEdit filter_te;
    bool renaming;
    int rename_idx;
    TextEdit rename_te;

    /* Dolphin-style type-ahead jump */
    char typeahead[64];
    double typeahead_until_ms;
    bool typeahead_matched;

    /* Cut visual dimming & archive copy-out clipboard */
    char **cut_paths;
    int cut_count;
    int copy_seq;

    /* Non-blocking child chooser for archive Add Files / Extract To */
    int picker_mode; /* 0=none, 1=add, 2=extract_all_to, 3=extract_sel_to */
    pid_t picker_pid;
    int picker_fd;
    char *picker_buf;
    size_t picker_len;
    size_t picker_cap;
    char picker_arc_path[PATH_MAX];
    char picker_arc_sub[PATH_MAX];
    char picker_arc_pass[256];
    char **picker_sel_members;
    int picker_sel_count;

    /* Overlays & modals */
    OverlayKind overlay;
    double ov_x, ov_y, ov_w, ov_h;
    MenuItem ctx_items[26];
    int ctx_count;
    int ctx_hover;
    int ctx_target_place;
    DesktopApp open_with_apps[12];
    int open_with_count;
    bool open_with_shown;
    int open_with_hover;

    /* Application Chooser overlay state */
    TextEdit app_search_te;
    char app_target_mime[96];
    char app_default_id[128];
    bool app_set_default;
    bool app_launch_after;
    DesktopApp app_rec[12];
    int app_rec_count;
    DesktopApp app_all[256];
    int app_all_count;
    int app_sel_idx; /* unified index into rec + all */
    int app_hover_idx;
    double app_scroll_y;

    TextEdit modal_te;
    char modal_obj_path[256]; /* for LUKS unlock */
    char arc_pass_path[PATH_MAX];
    char arc_pass_member[PATH_MAX];
    bool conflict_apply_all;
    PropsInfo props;

    /* Transient status toast */
    char toast_msg[256];
    bool toast_is_err;
    double toast_until_ms;

    OpProgress op_prog;
};

static double mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static Tab *cur_tab(AppUI *ui) { return &ui->tabs[ui->active_tab]; }

static void request_redraw(AppUI *ui) {
    if (ui->win) wl_win_request_redraw(ui->win);
}

static void arm_anim(AppUI *ui, int interval_ms) {
    if (ui->anim_fd < 0) return;
    struct itimerspec its = {0};
    its.it_value.tv_nsec = (long)interval_ms * 1000000L;
    its.it_interval.tv_nsec = (long)interval_ms * 1000000L;
    timerfd_settime(ui->anim_fd, 0, &its, NULL);
    ui->anim_armed = true;
}

static void disarm_anim(AppUI *ui) {
    if (ui->anim_fd < 0 || !ui->anim_armed) return;
    struct itimerspec its = {0};
    timerfd_settime(ui->anim_fd, 0, &its, NULL);
    ui->anim_armed = false;
}

static void show_toast(AppUI *ui, const char *msg, bool is_err) {
    if (!msg || !*msg) return;
    snprintf(ui->toast_msg, sizeof(ui->toast_msg), "%.255s", msg);
    ui->toast_is_err = is_err;
    ui->toast_until_ms = mono_ms() + 3500.0;
    arm_anim(ui, 100);
    request_redraw(ui);
}

/* ---------- State Persistence (~/.local/state/wlfm.conf) ---------- */

static void state_path(char *out, size_t out_sz) {
    const char *home = getenv("HOME");
    if (!home) { out[0] = '\0'; return; }
    snprintf(out, out_sz, "%.3900s/.local/state/wlfm.conf", home);
}

static void state_load(AppUI *ui, SortMode *sm, bool *asc, bool *df, bool *hid) {
    char p[PATH_MAX];
    state_path(p, sizeof(p));
    FILE *f = p[0] ? fopen(p, "r") : NULL;
    if (!f) return;
    char line[PATH_MAX + 64];
    while (fgets(line, sizeof(line), f)) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line, *v = eq + 1;
        if (strcmp(k, "list_mode") == 0) ui->list_mode = (atoi(v) != 0);
        else if (strcmp(k, "grid_icon_sz") == 0) {
            int s = atoi(v);
            if (s >= 64 && s <= 128) ui->grid_icon_sz = (s / 16) * 16;
        } else if (strcmp(k, "list_icon_sz") == 0) {
            int s = atoi(v);
            if (s == 18 || s == 24 || s == 32 || s == 40) ui->list_icon_sz = s;
        } else if (strcmp(k, "sidebar_w") == 0) {
            double sw = atof(v);
            if (sw >= SIDEBAR_MIN && sw <= SIDEBAR_MAX) ui->sidebar_w = floor(sw);
        } else if (strcmp(k, "sort_mode") == 0 && sm) {
            int m = atoi(v);
            if (m >= 0 && m <= 3) *sm = (SortMode)m;
        } else if (strcmp(k, "sort_asc") == 0 && asc) *asc = (atoi(v) != 0);
        else if (strcmp(k, "dirs_first") == 0 && df) *df = (atoi(v) != 0);
        else if (strcmp(k, "show_hidden") == 0 && hid) *hid = (atoi(v) != 0);
        else if (strcmp(k, "startup_last") == 0) ui->pref_startup_last = (atoi(v) != 0);
        else if (strcmp(k, "single_click") == 0) ui->pref_single_click = (atoi(v) != 0);
        else if (strcmp(k, "arc_browse") == 0) ui->pref_arc_browse = (atoi(v) != 0);
        else if (strcmp(k, "confirm_delete") == 0) ui->pref_confirm_delete = (atoi(v) != 0);
        else if (strcmp(k, "last_dir") == 0) {
            snprintf(ui->last_dir, sizeof(ui->last_dir), "%.4095s", v);
        } else if (strcmp(k, "chooser_dir") == 0) {
            snprintf(ui->chooser_last_dir, sizeof(ui->chooser_last_dir), "%.4095s", v);
        }
    }
    fclose(f);
}

static void state_save(AppUI *ui) {
    if (!ui->win) return; /* Never mutate user state during headless --render-shot */
    const char *home = getenv("HOME");
    if (!home) return;
    char dir[PATH_MAX], p[PATH_MAX], tmp[PATH_MAX];
    snprintf(dir, sizeof(dir), "%.3900s/.local/state", home);
    mkdir(dir, 0755);
    snprintf(p, sizeof(p), "%.3950s/wlfm.conf", dir);
    snprintf(tmp, sizeof(tmp), "%.3950s.tmp.%d", p, (int)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    Tab *t = cur_tab(ui);
    fprintf(f, "list_mode=%d\n", ui->list_mode ? 1 : 0);
    fprintf(f, "grid_icon_sz=%d\n", ui->grid_icon_sz);
    fprintf(f, "list_icon_sz=%d\n", ui->list_icon_sz);
    fprintf(f, "sidebar_w=%.0f\n", ui->sidebar_w);
    fprintf(f, "sort_mode=%d\n", (int)t->dl.sort_mode);
    fprintf(f, "sort_asc=%d\n", t->dl.sort_asc ? 1 : 0);
    fprintf(f, "dirs_first=%d\n", t->dl.dirs_first ? 1 : 0);
    fprintf(f, "show_hidden=%d\n", t->dl.show_hidden ? 1 : 0);
    fprintf(f, "startup_last=%d\n", ui->pref_startup_last ? 1 : 0);
    fprintf(f, "single_click=%d\n", ui->pref_single_click ? 1 : 0);
    fprintf(f, "arc_browse=%d\n", ui->pref_arc_browse ? 1 : 0);
    fprintf(f, "confirm_delete=%d\n", ui->pref_confirm_delete ? 1 : 0);
    if (ui->last_dir[0]) fprintf(f, "last_dir=%s\n", ui->last_dir);
    if (ui->chooser_last_dir[0]) fprintf(f, "chooser_dir=%s\n", ui->chooser_last_dir);
    fclose(f);
    rename(tmp, p);
}

/* ---------- Chooser Filter Matching ---------- */

static bool chooser_entry_matches(const AppUI *ui, const FileEntry *e) {
    if (!ui->is_chooser || e->is_dir) return true;
    if (ui->chooser.mode == CHOOSER_OPEN_DIR) return false;
    if (ui->chooser.filter_count <= 0 || ui->chooser.active_filter < 0 ||
        ui->chooser.active_filter >= ui->chooser.filter_count) {
        return true;
    }
    const char *pats = ui->chooser.filters[ui->chooser.active_filter].patterns;
    if (!pats[0] || strcmp(pats, "*") == 0 || strcmp(pats, "*.*") == 0) return true;

    const char *p = pats;
    while (*p) {
        const char *semi = strchr(p, ';');
        size_t l = semi ? (size_t)(semi - p) : strlen(p);
        if (l > 0 && l < 128) {
            char tok[128];
            memcpy(tok, p, l);
            tok[l] = '\0';
            if (strcmp(tok, "*") == 0 || strcmp(tok, "*.*") == 0) return true;
            if (strchr(tok, '/')) {
                /* MIME pattern like image/... or application/pdf */
                if (fnmatch(tok, e->mime, FNM_CASEFOLD) == 0) return true;
            } else {
                if (fnmatch(tok, e->name, FNM_CASEFOLD) == 0) return true;
            }
        }
        if (!semi) break;
        p = semi + 1;
    }
    return false;
}

static void rebuild_tab_view(AppUI *ui, Tab *t) {
    dirlist_rebuild_view(&t->dl);
    if (ui->is_chooser) {
        size_t w = 0;
        for (size_t i = 0; i < t->dl.vis_count; i++) {
            const FileEntry *e = &t->dl.all[t->dl.vis[i]];
            if (chooser_entry_matches(ui, e)) {
                t->dl.vis[w++] = t->dl.vis[i];
            }
        }
        t->dl.vis_count = w;
    }
}

/* ---------- Layout Geometry Helpers ---------- */

static double body_top_y(const AppUI *ui) {
    return HEADER_H + (!ui->is_chooser && !ui->is_archive_win && ui->tab_count >= 2 ? TABBAR_H : 0.0);
}

static int count_selected(const Tab *t) {
    int n = 0;
    for (size_t i = 0; i < t->dl.vis_count; i++) {
        if (t->dl.all[t->dl.vis[i]].selected) n++;
    }
    return n;
}

static bool has_status_bar(const AppUI *ui) {
    if (ui->op_prog.active) return true;
    if (ui->filter_active) return true;
    if (ui->toast_msg[0] && mono_ms() < ui->toast_until_ms) return true;
    if (!ui->is_chooser && count_selected(&ui->tabs[ui->active_tab]) >= 2) return true;
    return false;
}

static double bottom_reserved_h(const AppUI *ui) {
    double h = 0.0;
    if (ui->is_chooser) h += CHOOSER_BAR_H;
    if (has_status_bar(ui)) h += FOOT_H;
    return h;
}

static double body_bot_y(const AppUI *ui) {
    return (double)ui->win_h - bottom_reserved_h(ui);
}

static double vp_x(const AppUI *ui) { return ui->is_archive_win ? 0.0 : (ui->sidebar_w + 1.0); }
static bool has_arc_bar(const AppUI *ui) { return ui->tabs[ui->active_tab].arc != NULL; }
static double vp_y(const AppUI *ui) {
    return body_top_y(ui) + (has_arc_bar(ui) ? ARCBAR_H : 0.0) + (ui->list_mode ? COLHDR_H : 0.0);
}
static double vp_w(const AppUI *ui) { double w = (double)ui->win_w - vp_x(ui); return w > 1.0 ? w : 1.0; }
static double vp_h(const AppUI *ui) { double h = body_bot_y(ui) - vp_y(ui); return h > 1.0 ? h : 1.0; }

static void sync_view_prefs_to_tabs(AppUI *ui) {
    Tab *ct = cur_tab(ui);
    for (int i = 0; i < ui->tab_count; i++) {
        Tab *ot = &ui->tabs[i];
        ot->dl.sort_mode = ct->dl.sort_mode;
        ot->dl.sort_asc = ct->dl.sort_asc;
        ot->dl.dirs_first = ct->dl.dirs_first;
        ot->dl.show_hidden = ct->dl.show_hidden;
        rebuild_tab_view(ui, ot);
    }
    state_save(ui);
}

static double sidebar_content_h(const AppUI *ui) {
    double h = 34.0 + (double)ui->places.count * 30.0 + 12.0;
    int nd = udisks_count(ui->udisks);
    if (nd > 0) h += 44.0 + (double)nd * 30.0 + 12.0;
    return h;
}

static void clamp_sidebar_scroll(AppUI *ui) {
    double max_s = sidebar_content_h(ui) - (body_bot_y(ui) - body_top_y(ui));
    if (max_s < 0.0) max_s = 0.0;
    if (ui->sidebar_scroll_y < 0.0) ui->sidebar_scroll_y = 0.0;
    if (ui->sidebar_scroll_y > max_s) ui->sidebar_scroll_y = max_s;
}

typedef struct {
    int cols;
    double pad_x, pad_y;
    double cell_w, cell_h, row_step;
} GridMetrics;

static GridMetrics grid_metrics(const AppUI *ui) {
    GridMetrics gm;
    gm.pad_x = 16.0;
    gm.pad_y = 16.0;
    double avail = vp_w(ui) - gm.pad_x * 2.0;
    double min_cell = (double)ui->grid_icon_sz + 48.0;
    gm.cols = (int)floor(avail / min_cell);
    if (gm.cols < 1) gm.cols = 1;
    gm.cell_w = floor(avail / (double)gm.cols);
    gm.cell_h = (double)ui->grid_icon_sz + 56.0;
    gm.row_step = gm.cell_h + 10.0;
    return gm;
}

static double list_row_h(const AppUI *ui) { return (double)ui->list_icon_sz + 12.0; }
static double list_row_step(const AppUI *ui) { return list_row_h(ui) + 2.0; }
static double list_name_x(const AppUI *ui) { return vp_x(ui) + 16.0 + (double)ui->list_icon_sz + 10.0; }

static int list_step_size(int cur, int dir) {
    static const int steps[4] = { 18, 24, 32, 40 };
    int idx = 0;
    for (int i = 0; i < 4; i++) if (steps[i] == cur) { idx = i; break; }
    idx += (dir > 0) ? 1 : -1;
    if (idx < 0) idx = 0;
    if (idx > 3) idx = 3;
    return steps[idx];
}

static double content_total_h(const AppUI *ui, const Tab *t) {
    if (t->dl.vis_count == 0) return 0.0;
    if (ui->list_mode) return 8.0 + (double)t->dl.vis_count * list_row_step(ui) + 8.0;
    GridMetrics gm = grid_metrics(ui);
    int rows = (int)((t->dl.vis_count + (size_t)gm.cols - 1) / (size_t)gm.cols);
    return gm.pad_y + (double)rows * gm.row_step + 12.0;
}

static void clamp_scroll(AppUI *ui, Tab *t) {
    double max_s = content_total_h(ui, t) - vp_h(ui);
    if (max_s < 0.0) max_s = 0.0;
    if (t->target_scroll_y < 0.0) t->target_scroll_y = 0.0;
    if (t->target_scroll_y > max_s) t->target_scroll_y = max_s;
    if (t->scroll_y < 0.0) t->scroll_y = 0.0;
    if (t->scroll_y > max_s) t->scroll_y = max_s;
}

static void item_rect(const AppUI *ui, const Tab *t, int idx,
                      double *rx, double *ry, double *rw, double *rh) {
    if (ui->list_mode) {
        *rx = vp_x(ui) + 8.0;
        *ry = vp_y(ui) + 5.0 + (double)idx * list_row_step(ui) - t->scroll_y;
        *rw = vp_w(ui) - 16.0;
        *rh = list_row_h(ui);
    } else {
        GridMetrics gm = grid_metrics(ui);
        int col = idx % gm.cols;
        int row = idx / gm.cols;
        *rx = vp_x(ui) + gm.pad_x + (double)col * gm.cell_w + 4.0;
        *ry = vp_y(ui) + gm.pad_y + (double)row * gm.row_step - t->scroll_y;
        *rw = gm.cell_w - 8.0;
        *rh = gm.cell_h;
    }
}

static int hit_test_item(const AppUI *ui, const Tab *t, double x, double y) {
    if (x < vp_x(ui) || x > (double)ui->win_w - 10.0 || y < vp_y(ui) || y >= body_bot_y(ui)) return -1;
    if (ui->list_mode) {
        double step = list_row_step(ui), rh = list_row_h(ui);
        double rel_y = y - vp_y(ui) + t->scroll_y - 5.0;
        if (rel_y < 0.0) return -1;
        int idx = (int)(rel_y / step);
        if (idx >= 0 && (size_t)idx < t->dl.vis_count) {
            if (rel_y - (double)idx * step <= rh) return idx;
        }
        return -1;
    }
    GridMetrics gm = grid_metrics(ui);
    double rel_x = x - (vp_x(ui) + gm.pad_x);
    double rel_y = y - vp_y(ui) + t->scroll_y - gm.pad_y;
    if (rel_x < 0.0 || rel_y < 0.0) return -1;
    int col = (int)(rel_x / gm.cell_w);
    int row = (int)(rel_y / gm.row_step);
    if (col < 0 || col >= gm.cols) return -1;
    if (rel_y - (double)row * gm.row_step > gm.cell_h) return -1;
    int idx = row * gm.cols + col;
    if (idx >= 0 && (size_t)idx < t->dl.vis_count) return idx;
    return -1;
}

static void ensure_idx_visible(AppUI *ui, Tab *t, int idx) {
    if (idx < 0 || (size_t)idx >= t->dl.vis_count) return;
    double rx, ry, rw, rh;
    item_rect(ui, t, idx, &rx, &ry, &rw, &rh);
    double top = vp_y(ui) + 6.0;
    double bot = body_bot_y(ui) - 6.0;
    bool moved = false;
    if (ry < top) {
        t->target_scroll_y -= (top - ry);
        moved = true;
    } else if (ry + rh > bot) {
        t->target_scroll_y += ((ry + rh) - bot);
        moved = true;
    }
    if (moved) {
        clamp_scroll(ui, t);
        if (ui->win) wl_win_set_animating(ui->win, true);
        else t->scroll_y = t->target_scroll_y;
    }
}

static void tab_close_arc(Tab *t) {
    if (t->arc) {
        arc_close(t->arc);
        t->arc = NULL;
    }
    t->arc_subpath[0] = '\0';
    t->arc_pass[0] = '\0';
    t->arc_parent_dir[0] = '\0';
}

/* ---------- Navigation & Refresh ---------- */

static void update_win_title(AppUI *ui) {
    if (!ui->win) return;
    if (ui->is_chooser) {
        if (ui->chooser.title[0]) wl_win_set_title(ui->win, ui->chooser.title);
        else if (ui->chooser.mode == CHOOSER_SAVE) wl_win_set_title(ui->win, "Save File");
        else if (ui->chooser.mode == CHOOSER_OPEN_DIR) wl_win_set_title(ui->win, "Select Folder");
        else wl_win_set_title(ui->win, "Open File");
        return;
    }
    Tab *t = cur_tab(ui);
    char title[256];
    if (t->arc) {
        const char *b = strrchr(arc_path(t->arc), '/');
        snprintf(title, sizeof(title), "%.180s — wlfm", (b && b[1]) ? b + 1 : arc_path(t->arc));
    } else if (t->dl.is_trash) {
        snprintf(title, sizeof(title), "Trash — wlfm");
    } else if (t->dl.is_search) {
        snprintf(title, sizeof(title), "Search: %.180s — wlfm", ui->filter_te.buf);
    } else {
        const char *home = getenv("HOME");
        if (home && strcmp(t->dl.path, home) == 0) snprintf(title, sizeof(title), "Home — wlfm");
        else {
            const char *b = strrchr(t->dl.path, '/');
            snprintf(title, sizeof(title), "%.180s — wlfm", (b && b[1]) ? b + 1 : "/");
        }
    }
    wl_win_set_title(ui->win, title);
}

static void sync_watcher(AppUI *ui) {
    Tab *t = cur_tab(ui);
    if (t->arc) {
        fs_watch_clear(&ui->watcher);
    } else if (t->dl.is_trash) {
        char tf[PATH_MAX];
        trash_home_files_dir(tf, sizeof(tf));
        fs_watch_set(&ui->watcher, tf);
    } else if (t->dl.path[0]) {
        fs_watch_set(&ui->watcher, t->dl.path);
    }
}

static void record_tab_hist(Tab *t, const char *entry) {
    if (t->hist_count == 0 || strcmp(t->hist[t->hist_pos], entry) != 0) {
        if (t->hist_pos + 1 < MAX_HIST) {
            if (t->hist_count > 0) t->hist_pos++;
            snprintf(t->hist[t->hist_pos], PATH_MAX, "%.4095s", entry);
            t->hist_count = t->hist_pos + 1;
        } else {
            memmove(&t->hist[0], &t->hist[1], (MAX_HIST - 1) * PATH_MAX);
            t->hist_pos = MAX_HIST - 1;
            t->hist_count = MAX_HIST;
            snprintf(t->hist[t->hist_pos], PATH_MAX, "%.4095s", entry);
        }
    }
}

static void navigate_tab(AppUI *ui, Tab *t, const char *dest, bool record_hist);

static bool open_archive_in_tab(AppUI *ui, Tab *t, const char *arc_file, const char *subpath,
                                const char *pass, bool record_hist) {
    if (!arc_file || !*arc_file) return false;
    bool reuse = (t->arc && strcmp(arc_path(t->arc), arc_file) == 0 && (!pass || !*pass));
    if (!reuse) {
        bool needs_pass = false;
        char err[256] = {0};
        ArcArchive *na = arc_open(arc_file, pass, &needs_pass, err, sizeof(err));
        if (!na) {
            if (needs_pass) {
                snprintf(ui->arc_pass_path, sizeof(ui->arc_pass_path), "%.4095s", arc_file);
                ui->arc_pass_member[0] = '\0';
                te_clear(&ui->modal_te);
                ui->overlay = OVERLAY_ARC_PASS;
                request_redraw(ui);
                return false;
            }
            show_toast(ui, err[0] ? err : "Cannot open archive", true);
            return false;
        }
        tab_close_arc(t);
        t->arc = na;
        snprintf(t->arc_pass, sizeof(t->arc_pass), "%.255s", pass ? pass : "");
        const char *sl = strrchr(arc_file, '/');
        if (sl == arc_file) snprintf(t->arc_parent_dir, sizeof(t->arc_parent_dir), "/");
        else if (sl) {
            size_t pl = (size_t)(sl - arc_file);
            if (pl >= sizeof(t->arc_parent_dir)) pl = sizeof(t->arc_parent_dir) - 1;
            memcpy(t->arc_parent_dir, arc_file, pl);
            t->arc_parent_dir[pl] = '\0';
        } else {
            snprintf(t->arc_parent_dir, sizeof(t->arc_parent_dir), "/");
        }
    }

    ui->overlay = OVERLAY_NONE;
    ui->renaming = false;
    ui->editing_path = false;
    ui->filter_active = false;
    ui->filter_recursive = false;
    te_clear(&ui->filter_te);
    t->dl.filter[0] = '\0';
    ui->typeahead[0] = '\0';

    snprintf(t->arc_subpath, sizeof(t->arc_subpath), "%.4095s", subpath ? subpath : "");
    arc_populate_dirlist(t->arc, t->arc_subpath, &t->dl, ui->mime);
    rebuild_tab_view(ui, t);
    t->scroll_y = 0.0;
    t->target_scroll_y = 0.0;
    t->focus_idx = (t->dl.vis_count > 0) ? 0 : -1;
    t->anchor_idx = t->focus_idx;

    if (record_hist) {
        char hstr[PATH_MAX];
        if (t->arc_subpath[0]) snprintf(hstr, sizeof(hstr), "arc:%.2000s::%.2000s", arc_file, t->arc_subpath);
        else snprintf(hstr, sizeof(hstr), "arc:%.4000s", arc_file);
        record_tab_hist(t, hstr);
    }

    thumbs_invalidate_queue(ui->thumbs);
    if (t == cur_tab(ui)) {
        sync_watcher(ui);
        update_win_title(ui);
    }
    request_redraw(ui);
    return true;
}

static void navigate_tab(AppUI *ui, Tab *t, const char *dest, bool record_hist) {
    if (!dest || !*dest) return;
    if (strncmp(dest, "arc:", 4) == 0) {
        const char *spec = dest + 4;
        const char *sep = strstr(spec, "::");
        char af[PATH_MAX], sub[PATH_MAX] = {0};
        if (sep) {
            size_t al = (size_t)(sep - spec);
            if (al >= sizeof(af)) al = sizeof(af) - 1;
            memcpy(af, spec, al);
            af[al] = '\0';
            snprintf(sub, sizeof(sub), "%.4095s", sep + 2);
        } else {
            snprintf(af, sizeof(af), "%.4095s", spec);
        }
        open_archive_in_tab(ui, t, af, sub, t->arc_pass, record_hist);
        return;
    }

    tab_close_arc(t);
    ui->overlay = OVERLAY_NONE;
    ui->renaming = false;
    ui->editing_path = false;
    ui->filter_active = false;
    ui->filter_recursive = false;
    te_clear(&ui->filter_te);
    t->dl.filter[0] = '\0';
    ui->typeahead[0] = '\0';

    char err[256] = {0};
    bool ok = false;
    if (strcmp(dest, "trash:/") == 0) {
        ok = trash_list(&t->dl, ui->mime);
    } else {
        ok = fs_load_dir(&t->dl, dest, ui->mime, err, sizeof(err));
    }
    if (!ok) {
        show_toast(ui, err[0] ? err : "Cannot open directory", true);
        return;
    }

    rebuild_tab_view(ui, t);
    t->scroll_y = 0.0;
    t->target_scroll_y = 0.0;
    t->focus_idx = (t->dl.vis_count > 0) ? 0 : -1;
    t->anchor_idx = t->focus_idx;

    if (record_hist) record_tab_hist(t, t->dl.path);
    if (!ui->is_chooser && !ui->is_archive_win && !t->dl.is_trash && t->dl.path[0] == '/') {
        snprintf(ui->last_dir, sizeof(ui->last_dir), "%.4095s", t->dl.path);
        state_save(ui);
    }

    thumbs_invalidate_queue(ui->thumbs);
    if (t == cur_tab(ui)) {
        sync_watcher(ui);
        update_win_title(ui);
    }
    request_redraw(ui);
}

static void reload_current_tab(AppUI *ui) {
    Tab *t = cur_tab(ui);
    char prev_focus[NAME_MAX + 1] = {0};
    if (t->focus_idx >= 0 && (size_t)t->focus_idx < t->dl.vis_count) {
        snprintf(prev_focus, sizeof(prev_focus), "%s", t->dl.all[t->dl.vis[t->focus_idx]].name);
    }
    double prev_scroll = t->target_scroll_y;

    if (t->arc) {
        char af[PATH_MAX], sub[PATH_MAX], pass[256], parent[PATH_MAX];
        snprintf(af, sizeof(af), "%s", arc_path(t->arc));
        snprintf(sub, sizeof(sub), "%s", t->arc_subpath);
        snprintf(pass, sizeof(pass), "%s", t->arc_pass);
        snprintf(parent, sizeof(parent), "%s", t->arc_parent_dir);

        bool needs_pass = false;
        char err[256] = {0};
        ArcArchive *na = arc_open(af, pass, &needs_pass, err, sizeof(err));
        if (!na) {
            tab_close_arc(t);
            navigate_tab(ui, t, parent[0] ? parent : "/", true);
            return;
        }
        arc_close(t->arc);
        t->arc = na;
        arc_populate_dirlist(t->arc, sub, &t->dl, ui->mime);
        if (t->dl.all_count == 0 && sub[0]) {
            t->arc_subpath[0] = '\0';
            arc_populate_dirlist(t->arc, "", &t->dl, ui->mime);
        }
        rebuild_tab_view(ui, t);
        t->scroll_y = t->target_scroll_y = prev_scroll;
        clamp_scroll(ui, t);
        t->focus_idx = -1;
        if (prev_focus[0]) {
            for (size_t i = 0; i < t->dl.vis_count; i++) {
                if (strcmp(t->dl.all[t->dl.vis[i]].name, prev_focus) == 0) {
                    t->focus_idx = (int)i;
                    break;
                }
            }
        }
        request_redraw(ui);
        return;
    }

    char path_copy[PATH_MAX];
    snprintf(path_copy, sizeof(path_copy), "%s", t->dl.path);

    char err[256] = {0};
    if (t->dl.is_trash) {
        trash_list(&t->dl, ui->mime);
    } else if (t->dl.is_search) {
        fs_run_recursive_search(&t->dl, path_copy, ui->filter_te.buf, ui->mime);
    } else if (!fs_load_dir(&t->dl, path_copy, ui->mime, err, sizeof(err))) {
        /* Deleted / unmounted CWD recovery: step cleanly up to nearest existing parent */
        struct stat st;
        char probe[PATH_MAX];
        snprintf(probe, sizeof(probe), "%s", path_copy);
        while (strcmp(probe, "/") != 0) {
            char *sl = strrchr(probe, '/');
            if (!sl || sl == probe) { snprintf(probe, sizeof(probe), "/"); break; }
            *sl = '\0';
            if (stat(probe, &st) == 0 && S_ISDIR(st.st_mode)) break;
        }
        navigate_tab(ui, t, probe, true);
        show_toast(ui, "Folder removed — moved to parent", false);
        return;
    }

    rebuild_tab_view(ui, t);
    t->scroll_y = prev_scroll;
    t->target_scroll_y = prev_scroll;
    clamp_scroll(ui, t);

    t->focus_idx = -1;
    if (prev_focus[0]) {
        for (size_t i = 0; i < t->dl.vis_count; i++) {
            if (strcmp(t->dl.all[t->dl.vis[i]].name, prev_focus) == 0) {
                t->focus_idx = (int)i;
                break;
            }
        }
    }
    request_redraw(ui);
}

static void open_new_tab(AppUI *ui, const char *path) {
    if (ui->is_chooser || ui->tab_count >= MAX_TABS) return;
    int idx = ui->tab_count++;
    Tab *nt = &ui->tabs[idx];
    memset(nt, 0, sizeof(*nt));
    dirlist_init(&nt->dl);
    Tab *ct = cur_tab(ui);
    nt->dl.sort_mode = ct->dl.sort_mode;
    nt->dl.sort_asc = ct->dl.sort_asc;
    nt->dl.dirs_first = ct->dl.dirs_first;
    nt->dl.show_hidden = ct->dl.show_hidden;
    ui->active_tab = idx;
    navigate_tab(ui, nt, path, true);
}

static void close_tab(AppUI *ui, int idx) {
    if (ui->tab_count <= 1 || idx < 0 || idx >= ui->tab_count) return;
    tab_close_arc(&ui->tabs[idx]);
    dirlist_free(&ui->tabs[idx].dl);
    if (idx < ui->tab_count - 1) {
        memmove(&ui->tabs[idx], &ui->tabs[idx + 1], (size_t)(ui->tab_count - 1 - idx) * sizeof(Tab));
    }
    ui->tab_count--;
    if (ui->active_tab >= ui->tab_count) ui->active_tab = ui->tab_count - 1;
    sync_watcher(ui);
    update_win_title(ui);
    request_redraw(ui);
}

static void go_back(AppUI *ui) {
    Tab *t = cur_tab(ui);
    if (t->hist_pos > 0) {
        t->hist_pos--;
        char p[PATH_MAX];
        memcpy(p, t->hist[t->hist_pos], PATH_MAX);
        navigate_tab(ui, t, p, false);
    }
}

static void go_forward(AppUI *ui) {
    Tab *t = cur_tab(ui);
    if (t->hist_pos + 1 < t->hist_count) {
        t->hist_pos++;
        char p[PATH_MAX];
        memcpy(p, t->hist[t->hist_pos], PATH_MAX);
        navigate_tab(ui, t, p, false);
    }
}

static void select_name_in_tab(AppUI *ui, Tab *t, const char *name) {
    if (!name || !*name) return;
    for (size_t i = 0; i < t->dl.vis_count; i++) {
        if (strcmp(t->dl.all[t->dl.vis[i]].name, name) == 0) {
            for (size_t k = 0; k < t->dl.all_count; k++) t->dl.all[k].selected = false;
            t->dl.all[t->dl.vis[i]].selected = true;
            t->focus_idx = (int)i;
            t->anchor_idx = (int)i;
            ensure_idx_visible(ui, t, (int)i);
            break;
        }
    }
}

static void go_up(AppUI *ui) {
    Tab *t = cur_tab(ui);
    if (t->arc) {
        if (t->arc_subpath[0]) {
            char up[PATH_MAX];
            snprintf(up, sizeof(up), "%s", t->arc_subpath);
            char *sl = strrchr(up, '/');
            if (sl) *sl = '\0';
            else up[0] = '\0';
            char af[PATH_MAX];
            snprintf(af, sizeof(af), "%s", arc_path(t->arc));
            open_archive_in_tab(ui, t, af, up, t->arc_pass, true);
        } else if (!ui->is_archive_win) {
            char parent[PATH_MAX], base[NAME_MAX + 1] = {0};
            snprintf(parent, sizeof(parent), "%s", t->arc_parent_dir[0] ? t->arc_parent_dir : "/");
            const char *b = strrchr(arc_path(t->arc), '/');
            if (b && b[1]) snprintf(base, sizeof(base), "%.255s", b + 1);
            navigate_tab(ui, t, parent, true);
            select_name_in_tab(ui, t, base);
        }
        return;
    }
    if (t->dl.is_trash || strcmp(t->dl.path, "/") == 0) return;
    char parent[PATH_MAX];
    snprintf(parent, sizeof(parent), "%s", t->dl.path);
    char *sl = strrchr(parent, '/');
    if (sl == parent) parent[1] = '\0';
    else if (sl) *sl = '\0';
    navigate_tab(ui, t, parent, true);
}

/* ---------- Selection & Chooser Commit ---------- */

static void clear_selection(Tab *t) {
    for (size_t i = 0; i < t->dl.all_count; i++) t->dl.all[i].selected = false;
}

static int collect_selected_paths(Tab *t, char ***out, bool trash_info_instead) {
    int cnt = 0;
    for (size_t i = 0; i < t->dl.vis_count; i++) {
        if (t->dl.all[t->dl.vis[i]].selected) cnt++;
    }
    if (cnt == 0 && t->focus_idx >= 0 && (size_t)t->focus_idx < t->dl.vis_count) {
        t->dl.all[t->dl.vis[t->focus_idx]].selected = true;
        cnt = 1;
    }
    if (cnt == 0) { *out = NULL; return 0; }
    char **arr = calloc((size_t)cnt, sizeof(char *));
    if (!arr) { *out = NULL; return 0; }
    int k = 0;
    for (size_t i = 0; i < t->dl.vis_count; i++) {
        FileEntry *e = &t->dl.all[t->dl.vis[i]];
        if (e->selected) {
            arr[k++] = strdup(trash_info_instead ? e->trash_info_path : e->full_path);
        }
    }
    *out = arr;
    return k;
}

static void free_paths(char **arr, int cnt) {
    for (int i = 0; i < cnt; i++) free(arr[i]);
    free(arr);
}

static void chooser_accept_paths(AppUI *ui, char **paths, int count) {
    free_paths(ui->chooser_res, ui->chooser_res_count);
    ui->chooser_res = calloc((size_t)count, sizeof(char *));
    for (int i = 0; i < count; i++) ui->chooser_res[i] = strdup(paths[i]);
    ui->chooser_res_count = count;
    Tab *t = cur_tab(ui);
    if (!t->dl.is_trash && t->dl.path[0]) {
        snprintf(ui->chooser_last_dir, sizeof(ui->chooser_last_dir), "%s", t->dl.path);
    }
    state_save(ui);
    if (ui->win) wl_win_close(ui->win);
}

static void chooser_try_accept(AppUI *ui) {
    Tab *t = cur_tab(ui);
    if (t->dl.is_trash) {
        show_toast(ui, "Choose a real directory", true);
        return;
    }

    if (ui->chooser.mode == CHOOSER_SAVE) {
        const char *fn = ui->save_te.buf;
        if (!fn[0] || strchr(fn, '/') != NULL) {
            show_toast(ui, "Enter a valid filename", true);
            return;
        }
        char full[PATH_MAX];
        if (strcmp(t->dl.path, "/") == 0) snprintf(full, sizeof(full), "/%.255s", fn);
        else snprintf(full, sizeof(full), "%.3800s/%.255s", t->dl.path, fn);

        struct stat st;
        if (lstat(full, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                navigate_tab(ui, t, full, true);
                return;
            }
            snprintf(ui->pending_save_path, sizeof(ui->pending_save_path), "%s", full);
            ui->overlay = OVERLAY_CONFIRM_OVERWRITE;
            request_redraw(ui);
            return;
        }
        char *p[1] = { full };
        chooser_accept_paths(ui, p, 1);
        return;
    }

    if (ui->chooser.mode == CHOOSER_OPEN_DIR) {
        const char *chosen = t->dl.path;
        for (size_t i = 0; i < t->dl.vis_count; i++) {
            FileEntry *e = &t->dl.all[t->dl.vis[i]];
            if (e->selected && e->is_dir) { chosen = e->full_path; break; }
        }
        char *p[1] = { (char *)chosen };
        chooser_accept_paths(ui, p, 1);
        return;
    }

    /* CHOOSER_OPEN / CHOOSER_OPEN_MULTI */
    char **sel = NULL;
    int cnt = 0;
    for (size_t i = 0; i < t->dl.vis_count; i++) {
        FileEntry *e = &t->dl.all[t->dl.vis[i]];
        if (e->selected && !e->is_dir) cnt++;
    }
    if (cnt == 0) {
        /* If a single folder is highlighted, enter it */
        if (t->focus_idx >= 0 && (size_t)t->focus_idx < t->dl.vis_count &&
            t->dl.all[t->dl.vis[t->focus_idx]].is_dir) {
            char dst[PATH_MAX];
            snprintf(dst, sizeof(dst), "%s", t->dl.all[t->dl.vis[t->focus_idx]].full_path);
            navigate_tab(ui, t, dst, true);
        } else {
            show_toast(ui, "Select a file", true);
        }
        return;
    }
    if (ui->chooser.mode == CHOOSER_OPEN && cnt > 1) cnt = 1;
    sel = calloc((size_t)cnt, sizeof(char *));
    int k = 0;
    for (size_t i = 0; i < t->dl.vis_count && k < cnt; i++) {
        FileEntry *e = &t->dl.all[t->dl.vis[i]];
        if (e->selected && !e->is_dir) sel[k++] = strdup(e->full_path);
    }
    chooser_accept_paths(ui, sel, k);
    free_paths(sel, k);
}

static void set_cut_visual(AppUI *ui, char **paths, int cnt) {
    free_paths(ui->cut_paths, ui->cut_count);
    ui->cut_paths = NULL;
    ui->cut_count = 0;
    if (cnt > 0 && paths) {
        ui->cut_paths = calloc((size_t)cnt, sizeof(char *));
        if (ui->cut_paths) {
            for (int i = 0; i < cnt; i++) ui->cut_paths[i] = strdup(paths[i]);
            ui->cut_count = cnt;
        }
    }
}

static bool is_path_cut(const AppUI *ui, const char *path) {
    for (int i = 0; i < ui->cut_count; i++) {
        if (strcmp(ui->cut_paths[i], path) == 0) return true;
    }
    return false;
}

static void find_self_exe(char *out, size_t out_sz) {
    ssize_t n = readlink("/proc/self/exe", out, out_sz - 1);
    if (n > 0) {
        out[n] = '\0';
        return;
    }
    snprintf(out, out_sz, "wlfm");
}

static void spawn_archive_window(const char *archive_path) {
    if (!archive_path || !*archive_path) return;
    char exe[PATH_MAX];
    find_self_exe(exe, sizeof(exe));
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execl(exe, exe, "--archive", archive_path, (char *)NULL);
        _exit(127);
    }
}

static void picker_close(AppUI *ui) {
    if (ui->picker_fd >= 0) { close(ui->picker_fd); ui->picker_fd = -1; }
    if (ui->picker_pid > 0) { waitpid(ui->picker_pid, NULL, WNOHANG); ui->picker_pid = -1; }
    free(ui->picker_buf);
    ui->picker_buf = NULL;
    ui->picker_len = 0;
    ui->picker_cap = 0;
    free_paths(ui->picker_sel_members, ui->picker_sel_count);
    ui->picker_sel_members = NULL;
    ui->picker_sel_count = 0;
    ui->picker_mode = 0;
}

static void arc_start_picker(AppUI *ui, int mode) {
    Tab *t = cur_tab(ui);
    if (!t->arc) return;
    if (ui->picker_fd >= 0) {
        show_toast(ui, "File picker already open", false);
        return;
    }
    if (mode == 1 && !arc_is_writable(t->arc)) {
        show_toast(ui, "Archive format is read-only", true);
        return;
    }

    char **sel_mem = NULL;
    int sel_cnt = 0;
    if (mode == 3) {
        sel_cnt = collect_selected_paths(t, &sel_mem, false);
        if (sel_cnt <= 0) mode = 2; /* fall back to Extract All To */
    }

    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) != 0) {
        free_paths(sel_mem, sel_cnt);
        return;
    }

    char exe[PATH_MAX];
    find_self_exe(exe, sizeof(exe));
    const char *init_dir = t->arc_parent_dir[0] ? t->arc_parent_dir : getenv("HOME");
    if (!init_dir) init_dir = "/";

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        free_paths(sel_mem, sel_cnt);
        return;
    }
    if (pid == 0) {
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[0]);
        close(pfd[1]);
        if (mode == 1) {
            execl(exe, exe, "--chooser", "multi", "--null",
                  "--title", "Add Files to Archive", "--accept", "Add",
                  "--dir", init_dir, (char *)NULL);
        } else {
            execl(exe, exe, "--chooser", "dir", "--null",
                  "--title", "Extract Archive To", "--accept", "Extract Here",
                  "--dir", init_dir, (char *)NULL);
        }
        _exit(127);
    }

    close(pfd[1]);
    fcntl(pfd[0], F_SETFL, O_NONBLOCK);
    ui->picker_pid = pid;
    ui->picker_fd = pfd[0];
    ui->picker_mode = mode;
    snprintf(ui->picker_arc_path, sizeof(ui->picker_arc_path), "%s", arc_path(t->arc));
    snprintf(ui->picker_arc_sub, sizeof(ui->picker_arc_sub), "%s", t->arc_subpath);
    snprintf(ui->picker_arc_pass, sizeof(ui->picker_arc_pass), "%s", t->arc_pass);
    ui->picker_sel_members = sel_mem;
    ui->picker_sel_count = sel_cnt;
}

static int arc_stage_selected_to_tmp(AppUI *ui, Tab *t, char ***out_paths) {
    *out_paths = NULL;
    if (!t->arc) return 0;
    char **members = NULL;
    int mcnt = collect_selected_paths(t, &members, false);
    if (mcnt <= 0) return 0;

    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) rt = "/tmp";
    char stage_dir[PATH_MAX];
    ui->copy_seq++;
    snprintf(stage_dir, sizeof(stage_dir), "%.3800s/wlfm-preview-%d", rt, (int)getpid());
    mkdir(stage_dir, 0700);
    snprintf(stage_dir, sizeof(stage_dir), "%.3800s/wlfm-preview-%d/s%d", rt, (int)getpid(), ui->copy_seq);
    mkdir(stage_dir, 0700);

    bool cancel = false;
    int done = 0;
    char err[256] = {0};
    bool ok = arc_extract_selected(arc_path(t->arc), members, mcnt, stage_dir,
                                   t->arc_pass, &cancel, &done, err, sizeof(err));
    if (!ok) {
        free_paths(members, mcnt);
        show_toast(ui, err[0] ? err : "Archive extract failed", true);
        return 0;
    }

    char **res = calloc((size_t)mcnt, sizeof(char *));
    int n = 0;
    for (int i = 0; i < mcnt; i++) {
        const char *sl = strrchr(members[i], '/');
        const char *base = sl ? sl + 1 : members[i];
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%.2000s/%.2000s", stage_dir, base);
        struct stat st;
        if (lstat(full, &st) == 0) res[n++] = strdup(full);
    }
    free_paths(members, mcnt);
    if (n == 0) { free(res); return 0; }
    *out_paths = res;
    return n;
}

/* ---------- App Chooser Overlay Helpers ---------- */

static void app_chooser_rebuild(AppUI *ui) {
    ui->app_rec_count = 0;
    if (!ui->app_search_te.buf[0]) {
        ui->app_rec_count = mime_apps_for_type(ui->mime, ui->app_target_mime, ui->app_rec, 8);
    }
    ui->app_all_count = mime_all_apps(ui->mime, ui->app_search_te.buf, ui->app_all, 256);
    int total = ui->app_rec_count + ui->app_all_count;
    if (ui->app_sel_idx >= total) ui->app_sel_idx = total - 1;
    if (ui->app_sel_idx < 0 && total > 0) ui->app_sel_idx = 0;
    ui->app_scroll_y = 0.0;
}

static const DesktopApp *app_chooser_get(const AppUI *ui, int idx) {
    if (idx < 0) return NULL;
    if (idx < ui->app_rec_count) return &ui->app_rec[idx];
    int j = idx - ui->app_rec_count;
    if (j < ui->app_all_count) return &ui->app_all[j];
    return NULL;
}

static void open_app_chooser(AppUI *ui, const char *mime, bool set_default_init, bool launch_after) {
    snprintf(ui->app_target_mime, sizeof(ui->app_target_mime), "%.95s", mime ? mime : "application/octet-stream");
    DesktopApp def;
    if (mime_default_app(ui->mime, ui->app_target_mime, &def)) {
        snprintf(ui->app_default_id, sizeof(ui->app_default_id), "%s", def.desktop_id);
    } else {
        ui->app_default_id[0] = '\0';
    }
    ui->app_set_default = set_default_init;
    ui->app_launch_after = launch_after;
    te_clear(&ui->app_search_te);
    ui->app_sel_idx = 0;
    ui->app_hover_idx = -1;
    app_chooser_rebuild(ui);
    ui->overlay = OVERLAY_APP_CHOOSER;
    request_redraw(ui);
}

static void commit_app_chooser(AppUI *ui) {
    const DesktopApp *app = app_chooser_get(ui, ui->app_sel_idx);
    if (!app) return;
    if (ui->app_set_default) {
        if (mime_set_default(ui->mime, ui->app_target_mime, app->desktop_id)) {
            snprintf(ui->app_default_id, sizeof(ui->app_default_id), "%s", app->desktop_id);
            snprintf(ui->props.default_app, sizeof(ui->props.default_app), "%s", app->name);
            char msg[160];
            snprintf(msg, sizeof(msg), "Default for %.64s set to %.64s", ui->app_target_mime, app->name);
            show_toast(ui, msg, false);
        } else {
            show_toast(ui, "Failed saving mimeapps.list", true);
        }
    }
    if (ui->app_launch_after) {
        Tab *t = cur_tab(ui);
        char **paths = NULL;
        int cnt = collect_selected_paths(t, &paths, false);
        if (cnt > 0) {
            mime_launch_app(app, (const char **)paths, cnt);
            free_paths(paths, cnt);
        }
    }
    ui->overlay = ui->app_launch_after ? OVERLAY_NONE : OVERLAY_PROPS;
    request_redraw(ui);
}

/* ---------- Core Actions ---------- */

static void activate_entry(AppUI *ui, int vis_idx) {
    Tab *t = cur_tab(ui);
    if (vis_idx < 0 || (size_t)vis_idx >= t->dl.vis_count) return;
    FileEntry *e = &t->dl.all[t->dl.vis[vis_idx]];
    if (e->is_trash_entry) return;

    if (t->arc) {
        if (e->is_dir) {
            char af[PATH_MAX], sub[PATH_MAX];
            snprintf(af, sizeof(af), "%s", arc_path(t->arc));
            snprintf(sub, sizeof(sub), "%s", e->full_path);
            open_archive_in_tab(ui, t, af, sub, t->arc_pass, true);
        } else {
            char tmp[PATH_MAX], err[256] = {0};
            bool needs_pass = false;
            if (arc_extract_member_preview(arc_path(t->arc), e->full_path, t->arc_pass,
                                           tmp, sizeof(tmp), &needs_pass, err, sizeof(err))) {
                mime_open_file(ui->mime, tmp, e->mime);
            } else if (needs_pass) {
                snprintf(ui->arc_pass_path, sizeof(ui->arc_pass_path), "%s", arc_path(t->arc));
                snprintf(ui->arc_pass_member, sizeof(ui->arc_pass_member), "%s", e->full_path);
                te_clear(&ui->modal_te);
                ui->overlay = OVERLAY_ARC_PASS;
                request_redraw(ui);
            } else {
                show_toast(ui, err[0] ? err : "Cannot preview file", true);
            }
        }
        return;
    }

    if (e->link_url[0]) {
        if (strcmp(e->link_url, "trash:/") == 0) { navigate_tab(ui, t, "trash:/", true); return; }
        if (strncmp(e->link_url, "file://", 7) == 0) { navigate_tab(ui, t, e->link_url + 7, true); return; }
    }
    if (e->is_dir) {
        char dst[PATH_MAX];
        snprintf(dst, sizeof(dst), "%s", e->full_path);
        navigate_tab(ui, t, dst, true);
        return;
    }
    if (ui->is_chooser) {
        if (ui->chooser.mode == CHOOSER_SAVE) {
            te_set(&ui->save_te, e->name);
            chooser_try_accept(ui);
        } else if (ui->chooser.mode == CHOOSER_OPEN_MULTI) {
            if (e->selected) {
                chooser_try_accept(ui);
            } else {
                char *p[1] = { e->full_path };
                chooser_accept_paths(ui, p, 1);
            }
        } else if (ui->chooser.mode == CHOOSER_OPEN) {
            char *p[1] = { e->full_path };
            chooser_accept_paths(ui, p, 1);
        }
        return;
    }
    if (arc_is_archive_path(e->full_path, e->mime)) {
        if (ui->pref_arc_browse) {
            spawn_archive_window(e->full_path);
        } else {
            char *p[1] = { e->full_path };
            ops_start(ui->ops, OP_EXTRACT, p, 1, t->dl.path);
        }
        return;
    }
    mime_open_file(ui->mime, e->full_path, e->mime);
}

static void start_inline_rename(AppUI *ui) {
    Tab *t = cur_tab(ui);
    if (t->arc || t->dl.is_trash || t->focus_idx < 0 || (size_t)t->focus_idx >= t->dl.vis_count) return;
    FileEntry *e = &t->dl.all[t->dl.vis[t->focus_idx]];
    ui->overlay = OVERLAY_NONE;
    ui->renaming = true;
    ui->rename_idx = t->focus_idx;
    te_set(&ui->rename_te, e->name);
    te_select_stem(&ui->rename_te, e->is_dir);
    ensure_idx_visible(ui, t, t->focus_idx);
    request_redraw(ui);
}

static void commit_inline_rename(AppUI *ui) {
    if (!ui->renaming) return;
    Tab *t = cur_tab(ui);
    ui->renaming = false;
    if (ui->rename_idx < 0 || (size_t)ui->rename_idx >= t->dl.vis_count) return;
    FileEntry *e = &t->dl.all[t->dl.vis[ui->rename_idx]];
    char err[256] = {0}, np[PATH_MAX];
    if (!ops_rename_sync(ui->ops, e->full_path, ui->rename_te.buf, np, sizeof(np), err, sizeof(err))) {
        show_toast(ui, err, true);
    } else {
        reload_current_tab(ui);
    }
}

static void do_copy_or_cut(AppUI *ui, bool is_cut) {
    Tab *t = cur_tab(ui);
    if (t->dl.is_trash) return;
    if (t->arc) {
        if (is_cut) {
            show_toast(ui, "Archive items can only be copied or deleted", false);
            return;
        }
        char **staged = NULL;
        int n = arc_stage_selected_to_tmp(ui, t, &staged);
        if (n > 0) {
            wl_win_set_clipboard_files(ui->win, staged, n, false);
            free_paths(staged, n);
            char msg[64];
            snprintf(msg, sizeof(msg), "Copied %d archive item%s", n, n == 1 ? "" : "s");
            show_toast(ui, msg, false);
        }
        return;
    }
    char **paths = NULL;
    int cnt = collect_selected_paths(t, &paths, false);
    if (cnt <= 0) return;
    wl_win_set_clipboard_files(ui->win, paths, cnt, is_cut);
    set_cut_visual(ui, is_cut ? paths : NULL, is_cut ? cnt : 0);
    free_paths(paths, cnt);
    char msg[64];
    snprintf(msg, sizeof(msg), "%s %d item%s", is_cut ? "Cut" : "Copied", cnt, cnt == 1 ? "" : "s");
    show_toast(ui, msg, false);
}

static void do_paste(AppUI *ui, const char *dest_dir) {
    Tab *t = cur_tab(ui);
    if (t->arc) {
        if (!arc_is_writable(t->arc)) {
            show_toast(ui, "Archive format is read-only", true);
            return;
        }
        char **paths = NULL;
        bool is_cut = false;
        int cnt = wl_win_get_clipboard_files(ui->win, &paths, &is_cut);
        if (cnt <= 0) return;
        if (!ops_start_arc(ui->ops, OP_ARC_ADD, arc_path(t->arc), t->arc_subpath, t->arc_pass, paths, cnt, NULL)) {
            show_toast(ui, "Another file operation is in progress", true);
        }
        free_paths(paths, cnt);
        return;
    }
    if (t->dl.is_trash && !dest_dir) return;
    char **paths = NULL;
    bool is_cut = false;
    int cnt = wl_win_get_clipboard_files(ui->win, &paths, &is_cut);
    if (cnt <= 0) return;
    const char *dst = dest_dir ? dest_dir : t->dl.path;
    if (!ops_start(ui->ops, is_cut ? OP_MOVE : OP_COPY, paths, cnt, dst)) {
        show_toast(ui, "Another file operation is in progress", true);
    } else if (is_cut) {
        set_cut_visual(ui, NULL, 0);
    }
    free_paths(paths, cnt);
}

static void do_delete_perm_now(AppUI *ui) {
    Tab *t = cur_tab(ui);
    if (t->arc) {
        if (!arc_is_writable(t->arc)) {
            show_toast(ui, "Archive format is read-only", true);
            return;
        }
        char **p = NULL;
        int n = collect_selected_paths(t, &p, false);
        if (n > 0) {
            if (!ops_start_arc(ui->ops, OP_ARC_DELETE, arc_path(t->arc), t->arc_subpath, t->arc_pass, p, n, NULL))
                show_toast(ui, "Operation already running", true);
        }
        free_paths(p, n);
        return;
    }
    if (t->dl.is_trash) {
        char **p = NULL;
        int n = collect_selected_paths(t, &p, true);
        for (int i = 0; i < n; i++) trash_delete_item(p[i], NULL, 0);
        free_paths(p, n);
        reload_current_tab(ui);
        return;
    }
    char **p = NULL;
    int n = collect_selected_paths(t, &p, false);
    if (n > 0) ops_start(ui->ops, OP_DELETE_PERM, p, n, NULL);
    free_paths(p, n);
}

static void do_request_delete_perm(AppUI *ui) {
    Tab *t = cur_tab(ui);
    if (t->arc && !arc_is_writable(t->arc)) {
        show_toast(ui, "Archive format is read-only", true);
        return;
    }
    if (count_selected(t) == 0 && (t->focus_idx < 0 || (size_t)t->focus_idx >= t->dl.vis_count)) return;
    if (ui->pref_confirm_delete) {
        ui->overlay = OVERLAY_CONFIRM_DELETE;
        request_redraw(ui);
    } else {
        do_delete_perm_now(ui);
    }
}

static void do_trash_selected(AppUI *ui) {
    Tab *t = cur_tab(ui);
    if (t->arc || t->dl.is_trash) {
        do_request_delete_perm(ui);
        return;
    }
    char **paths = NULL;
    int cnt = collect_selected_paths(t, &paths, false);
    if (cnt <= 0) return;
    if (!ops_start(ui->ops, OP_TRASH, paths, cnt, NULL)) {
        show_toast(ui, "Operation already running", true);
    }
    free_paths(paths, cnt);
}

static void go_to_symlink_target(AppUI *ui, const char *link_path) {
    char real[PATH_MAX];
    if (!realpath(link_path, real)) {
        show_toast(ui, "Broken symlink target", true);
        return;
    }
    struct stat st;
    if (stat(real, &st) == 0 && S_ISDIR(st.st_mode)) {
        navigate_tab(ui, cur_tab(ui), real, true);
        return;
    }
    char parent[PATH_MAX];
    snprintf(parent, sizeof(parent), "%s", real);
    char *sl = strrchr(parent, '/');
    const char *base = sl ? sl + 1 : real;
    if (sl == parent) parent[1] = '\0';
    else if (sl) *sl = '\0';
    navigate_tab(ui, cur_tab(ui), parent, true);
    Tab *t = cur_tab(ui);
    for (size_t i = 0; i < t->dl.vis_count; i++) {
        if (strcmp(t->dl.all[t->dl.vis[i]].name, base) == 0) {
            clear_selection(t);
            t->dl.all[t->dl.vis[i]].selected = true;
            t->focus_idx = (int)i;
            ensure_idx_visible(ui, t, (int)i);
            break;
        }
    }
}

static void open_properties(AppUI *ui) {
    Tab *t = cur_tab(ui);
    int sel = count_selected(t);
    ops_dir_stats_cancel(ui->ops);
    memset(&ui->props, 0, sizeof(ui->props));

    if (sel >= 2) {
        ui->props.is_multi = true;
        char **dir_paths = NULL;
        int ndirs = 0;
        if (!t->arc) dir_paths = calloc((size_t)sel, sizeof(char *));
        for (size_t i = 0; i < t->dl.vis_count; i++) {
            FileEntry *e = &t->dl.all[t->dl.vis[i]];
            if (!e->selected) continue;
            if (e->is_dir) {
                ui->props.multi_dirs++;
                if (!t->arc && dir_paths && ndirs < sel) {
                    dir_paths[ndirs++] = e->full_path;
                }
            } else {
                ui->props.multi_files++;
                ui->props.base_bytes += (uint64_t)e->size;
                if (!t->arc) {
                    uint64_t db = 0;
                    fs_stat_times(e->full_path, NULL, NULL, NULL, &db);
                    ui->props.base_disk_bytes += db;
                }
            }
        }
        ui->props.bytes = ui->props.base_bytes;
        ui->props.disk_bytes = ui->props.base_disk_bytes;
        if (ndirs > 0 && ops_dir_stats_start(ui->ops, dir_paths, ndirs)) {
            ui->props.scanning = true;
        }
        free(dir_paths);
        snprintf(ui->props.name, sizeof(ui->props.name), "%d items selected", sel);
        snprintf(ui->props.full_path, sizeof(ui->props.full_path), "%s", t->dl.path);
        if (!t->arc && !t->dl.is_trash) fs_volume_info(t->dl.path, &ui->props.vol);
        ui->overlay = OVERLAY_PROPS;
        if (ui->win) wl_win_set_cursor(ui->win, CURSOR_DEFAULT);
        request_redraw(ui);
        return;
    }

    if (t->focus_idx < 0 || (size_t)t->focus_idx >= t->dl.vis_count) {
        /* Empty-space Properties: inspect the current directory itself */
        if (t->arc || t->dl.is_trash || !t->dl.path[0]) return;
        struct stat st;
        if (stat(t->dl.path, &st) != 0) return;
        const char *b = strrchr(t->dl.path, '/');
        snprintf(ui->props.name, sizeof(ui->props.name), "%s", (b && b[1]) ? b + 1 : "Root");
        snprintf(ui->props.full_path, sizeof(ui->props.full_path), "%s", t->dl.path);
        snprintf(ui->props.mime, sizeof(ui->props.mime), "Folder");
        fs_format_perms(st.st_mode, ui->props.perms, sizeof(ui->props.perms));
        ui->props.is_dir = true;
        time_t bt = 0, mt = 0, at = 0;
        fs_stat_times(t->dl.path, &bt, &mt, &at, NULL);
        fs_format_time_full(bt, ui->props.created_str, sizeof(ui->props.created_str));
        fs_format_time_full(mt ? mt : st.st_mtim.tv_sec, ui->props.mod_str, sizeof(ui->props.mod_str));
        fs_format_time_full(at ? at : st.st_atim.tv_sec, ui->props.accessed_str, sizeof(ui->props.accessed_str));
        fs_volume_info(t->dl.path, &ui->props.vol);
        char *dp[1] = { t->dl.path };
        if (ops_dir_stats_start(ui->ops, dp, 1)) ui->props.scanning = true;
        ui->overlay = OVERLAY_PROPS;
        if (ui->win) wl_win_set_cursor(ui->win, CURSOR_DEFAULT);
        request_redraw(ui);
        return;
    }

    FileEntry *e = &t->dl.all[t->dl.vis[t->focus_idx]];
    snprintf(ui->props.name, sizeof(ui->props.name), "%s", e->name);
    snprintf(ui->props.full_path, sizeof(ui->props.full_path), "%s",
             e->is_trash_entry ? e->orig_path : e->full_path);
    snprintf(ui->props.mime, sizeof(ui->props.mime), "%s", e->is_dir ? "Folder" : e->mime);
    fs_format_perms(e->mode, ui->props.perms, sizeof(ui->props.perms));
    ui->props.is_dir = e->is_dir;
    ui->props.is_symlink = e->is_symlink;
    ui->props.is_archive_entry = e->is_archive_entry;

    if (!e->is_archive_entry) {
        time_t bt = 0, mt = 0, at = 0;
        uint64_t db = 0;
        fs_stat_times(e->full_path, &bt, &mt, &at, &db);
        fs_format_time_full(bt, ui->props.created_str, sizeof(ui->props.created_str));
        fs_format_time_full(mt ? mt : e->mtime, ui->props.mod_str, sizeof(ui->props.mod_str));
        fs_format_time_full(at, ui->props.accessed_str, sizeof(ui->props.accessed_str));
        ui->props.disk_bytes = db;
        if (!e->is_trash_entry) fs_volume_info(e->full_path, &ui->props.vol);
    } else {
        fs_format_time_full(e->mtime, ui->props.mod_str, sizeof(ui->props.mod_str));
    }

    if (!e->is_dir) {
        DesktopApp def;
        if (mime_default_app(ui->mime, e->mime, &def)) {
            snprintf(ui->props.default_app, sizeof(ui->props.default_app), "%s", def.name);
        } else {
            snprintf(ui->props.default_app, sizeof(ui->props.default_app), "Not set");
        }
    }
    if (e->is_symlink && !e->is_archive_entry) {
        ssize_t n = readlink(e->full_path, ui->props.link_target, sizeof(ui->props.link_target) - 1);
        if (n >= 0) ui->props.link_target[n] = '\0';
    }
    if (e->is_dir && !e->is_archive_entry) {
        ui->props.disk_bytes = 0;
        char *dp[1] = { e->full_path };
        if (ops_dir_stats_start(ui->ops, dp, 1)) ui->props.scanning = true;
    } else {
        ui->props.bytes = (uint64_t)e->size;
    }
    ui->overlay = OVERLAY_PROPS;
    if (ui->win) wl_win_set_cursor(ui->win, CURSOR_DEFAULT);
    request_redraw(ui);
}

static void open_settings(AppUI *ui) {
    if (ui->is_chooser) return;
    thumbs_cache_stats(ui->thumbs, &ui->cache_bytes, &ui->cache_files);
    ui->overlay = OVERLAY_SETTINGS;
    if (ui->win) wl_win_set_cursor(ui->win, CURSOR_DEFAULT);
    request_redraw(ui);
}

/* ---------- UDisks2 Async Callbacks ---------- */

static void on_udisks_changed(void *ud) { request_redraw((AppUI *)ud); }

static void on_udisks_mount_done(bool ok, const char *mp_or_err, void *ud) {
    AppUI *ui = ud;
    if (ok && mp_or_err && mp_or_err[0] == '/') navigate_tab(ui, cur_tab(ui), mp_or_err, true);
    else show_toast(ui, mp_or_err && *mp_or_err ? mp_or_err : "Mount failed", !ok);
}

static void on_udisks_eject_done(bool ok, const char *msg, void *ud) {
    AppUI *ui = ud;
    show_toast(ui, msg && *msg ? msg : (ok ? "Unmounted" : "Eject failed"), !ok);
}

static void click_device_row(AppUI *ui, int dev_idx, bool eject_clicked) {
    const UdisksDev *d = udisks_get(ui->udisks, dev_idx);
    if (!d) return;

    if (eject_clicked && d->is_mounted && !d->is_root) {
        size_t ml = strlen(d->mount_point);
        const char *home = getenv("HOME");
        if (!home) home = "/";
        for (int i = 0; i < ui->tab_count; i++) {
            if (strncmp(ui->tabs[i].dl.path, d->mount_point, ml) == 0 &&
                (ui->tabs[i].dl.path[ml] == '/' || ui->tabs[i].dl.path[ml] == '\0')) {
                navigate_tab(ui, &ui->tabs[i], home, true);
            }
        }
        fs_watch_clear(&ui->watcher);
        sync_watcher(ui);
        udisks_eject_async(ui->udisks, d->obj_path, on_udisks_eject_done, ui);
        show_toast(ui, "Unmounting...", false);
        return;
    }

    if (d->is_mounted && d->mount_point[0]) {
        navigate_tab(ui, cur_tab(ui), d->mount_point, true);
    } else if (d->is_encrypted && !d->is_unlocked) {
        ui->overlay = OVERLAY_LUKS_PASS;
        te_clear(&ui->modal_te);
        snprintf(ui->modal_obj_path, sizeof(ui->modal_obj_path), "%s", d->obj_path);
        request_redraw(ui);
    } else {
        udisks_mount_async(ui->udisks, d->obj_path, on_udisks_mount_done, ui);
        show_toast(ui, "Mounting...", false);
    }
}

/* ---------- Context Menu ---------- */

static void add_ctx(AppUI *ui, const char *lbl, const char *hint, CtxAction act,
                    bool sep, bool danger, bool has_sub) {
    if (ui->ctx_count >= 26) return;
    MenuItem *m = &ui->ctx_items[ui->ctx_count++];
    memset(m, 0, sizeof(*m));
    snprintf(m->label, sizeof(m->label), "%s", lbl);
    snprintf(m->key_hint, sizeof(m->key_hint), "%s", hint ? hint : "");
    m->action = act;
    m->sep_after = sep;
    m->danger = danger;
    m->has_sub = has_sub;
}

static bool wllink_phone_connected(void) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    char path[108];
    if (rt && rt[0]) snprintf(path, sizeof(path), "%.90s/wllink.sock", rt);
    else snprintf(path, sizeof(path), "/tmp/wllink-%u.sock", (unsigned)getuid());

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    struct timeval tv = { .tv_sec = 0, .tv_usec = 40000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_un sun = {0};
    sun.sun_family = AF_UNIX;
    snprintf(sun.sun_path, sizeof(sun.sun_path), "%s", path);
    bool conn = false;
    if (connect(fd, (struct sockaddr *)&sun, sizeof(sun)) == 0 &&
        send(fd, "STATUS\n", 7, MSG_NOSIGNAL) == 7) {
        char buf[512];
        ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
        if (n > 0) {
            buf[n] = '\0';
            if (strstr(buf, "connected=1") != NULL) conn = true;
        }
    }
    close(fd);
    return conn;
}

static void open_context_menu(AppUI *ui, double x, double y, int item_idx, int place_idx) {
    Tab *t = cur_tab(ui);
    ui->ctx_count = 0;
    ui->ctx_hover = -1;
    ui->open_with_count = 0;
    ui->open_with_shown = false;
    ui->open_with_hover = -1;
    ui->ctx_target_place = place_idx;

    if (place_idx >= 0 && place_idx < ui->places.count) {
        PlaceItem *pl = &ui->places.items[place_idx];
        if (pl->is_trash) {
            add_ctx(ui, "Open Trash", "", CTX_ACT_OPEN, false, false, false);
            add_ctx(ui, "Empty Trash", "", CTX_ACT_EMPTY_TRASH, false, true, false);
        } else {
            if (!ui->is_chooser) add_ctx(ui, "Open in New Tab", "", CTX_ACT_OPEN_TAB, false, false, false);
            if (pl->is_user_bookmark) add_ctx(ui, "Unpin from Places", "", CTX_ACT_UNPIN_PLACE, false, false, false);
        }
    } else if (t->arc) {
        bool wr = arc_is_writable(t->arc);
        if (item_idx >= 0 && (size_t)item_idx < t->dl.vis_count) {
            add_ctx(ui, "Open", "Enter", CTX_ACT_OPEN, true, false, false);
            add_ctx(ui, "Extract Selected", "", CTX_ACT_ARC_EXTRACT_SEL, false, false, false);
            add_ctx(ui, "Extract All", "", CTX_ACT_ARC_EXTRACT_ALL, true, false, false);
            add_ctx(ui, "Copy", "Ctrl+C", CTX_ACT_COPY, !wr, false, false);
            if (wr) {
                add_ctx(ui, "Delete from Archive", "Del", CTX_ACT_ARC_DELETE, true, true, false);
            }
            add_ctx(ui, "Properties", "Alt+I", CTX_ACT_PROPS, false, false, false);
        } else {
            add_ctx(ui, "Extract All", "", CTX_ACT_ARC_EXTRACT_ALL, wr, false, false);
            if (wr) {
                add_ctx(ui, "Add Files...", "", CTX_ACT_ARC_ADD, false, false, false);
                add_ctx(ui, "Paste into Archive", "Ctrl+V", CTX_ACT_PASTE, false, false, false);
            }
        }
    } else if (t->dl.is_trash) {
        if (item_idx >= 0) {
            add_ctx(ui, "Restore", "", CTX_ACT_RESTORE, false, false, false);
            add_ctx(ui, "Delete Permanently", "S+Del", CTX_ACT_DELETE_PERM, true, true, false);
            add_ctx(ui, "Properties", "Alt+I", CTX_ACT_PROPS, false, false, false);
        } else {
            add_ctx(ui, "Empty Trash", "", CTX_ACT_EMPTY_TRASH, false, true, false);
        }
    } else if (item_idx >= 0 && (size_t)item_idx < t->dl.vis_count) {
        FileEntry *e = &t->dl.all[t->dl.vis[item_idx]];
        int sel = count_selected(t);
        add_ctx(ui, "Open", "Enter", CTX_ACT_OPEN, false, false, false);
        if (e->is_dir) {
            if (!ui->is_chooser) add_ctx(ui, "Open in New Tab", "", CTX_ACT_OPEN_TAB, false, false, false);
            add_ctx(ui, "Pin to Places", "", CTX_ACT_PIN_PLACE, !e->is_symlink, false, false);
        } else {
            ui->open_with_count = mime_apps_for_type(ui->mime, e->mime, ui->open_with_apps, 10);
            add_ctx(ui, "Open With", "", CTX_ACT_OPEN_WITH_SUB, false, false, true);
            if (sel == 1 && arc_is_archive_path(e->full_path, e->mime)) {
                add_ctx(ui, "Extract Here", "", CTX_ACT_EXTRACT, !e->is_symlink, false, false);
            } else if (!e->is_symlink && ui->ctx_count > 0) {
                ui->ctx_items[ui->ctx_count - 1].sep_after = true;
            }
        }
        if (e->is_symlink && sel == 1) {
            add_ctx(ui, "Go to Target", "", CTX_ACT_GO_TARGET, true, false, false);
        }
        add_ctx(ui, "Cut", "Ctrl+X", CTX_ACT_CUT, false, false, false);
        add_ctx(ui, "Copy", "Ctrl+C", CTX_ACT_COPY, false, false, false);
        if (sel == 1) add_ctx(ui, "Rename", "F2", CTX_ACT_RENAME, false, false, false);
        add_ctx(ui, "Compress (.zip)", "", CTX_ACT_COMPRESS_ZIP, false, false, false);
        add_ctx(ui, "Compress (.tar.zst)", "", CTX_ACT_COMPRESS_TARZST, true, false, false);
        if (!e->is_dir && wllink_phone_connected()) {
            add_ctx(ui, "Send to Phone", "", CTX_ACT_SEND_PHONE, true, false, false);
        }
        add_ctx(ui, "Move to Trash", "Del", CTX_ACT_TRASH, false, false, false);
        add_ctx(ui, "Delete Permanently", "S+Del", CTX_ACT_DELETE_PERM, true, true, false);
        add_ctx(ui, "Copy Path", "", CTX_ACT_COPY_PATH, false, false, false);
        add_ctx(ui, "Open Terminal Here", "F4", CTX_ACT_OPEN_TERM, false, false, false);
        add_ctx(ui, "Properties", "Alt+I", CTX_ACT_PROPS, false, false, false);
    } else {
        add_ctx(ui, "Paste", "Ctrl+V", CTX_ACT_PASTE, false, false, false);
        add_ctx(ui, "New Folder", "C+S+N", CTX_ACT_NEW_FOLDER, false, false, false);
        add_ctx(ui, "New File", "", CTX_ACT_NEW_FILE, true, false, false);
        add_ctx(ui, "Open Terminal Here", "F4", CTX_ACT_OPEN_TERM, false, false, false);
        add_ctx(ui, "Copy Path", "", CTX_ACT_COPY_PATH, true, false, false);
        add_ctx(ui, "Properties", "Alt+I", CTX_ACT_PROPS, false, false, false);
    }

    if (ui->ctx_count == 0) return;

    double mw = 218.0;
    double mh = 12.0;
    for (int i = 0; i < ui->ctx_count; i++) {
        mh += 28.0 + (ui->ctx_items[i].sep_after ? 9.0 : 0.0);
    }
    if (x + mw > (double)ui->win_w - 8.0) x = (double)ui->win_w - mw - 8.0;
    if (y + mh > (double)ui->win_h - 8.0) y = (double)ui->win_h - mh - 8.0;
    if (x < 8.0) x = 8.0;
    if (y < 8.0) y = 8.0;

    ui->ov_x = floor(x);
    ui->ov_y = floor(y);
    ui->ov_w = mw;
    ui->ov_h = mh;
    ui->overlay = OVERLAY_CTX;
    request_redraw(ui);
}

static void exec_ctx_action(AppUI *ui, CtxAction act) {
    Tab *t = cur_tab(ui);
    ui->overlay = OVERLAY_NONE;
    if (ui->win) wl_win_set_cursor(ui->win, CURSOR_DEFAULT);

    switch (act) {
    case CTX_ACT_OPEN:
        if (ui->ctx_target_place >= 0 && ui->ctx_target_place < ui->places.count)
            navigate_tab(ui, t, ui->places.items[ui->ctx_target_place].path, true);
        else activate_entry(ui, t->focus_idx);
        break;
    case CTX_ACT_OPEN_TAB:
        if (ui->ctx_target_place >= 0 && ui->ctx_target_place < ui->places.count)
            open_new_tab(ui, ui->places.items[ui->ctx_target_place].path);
        else if (t->focus_idx >= 0 && (size_t)t->focus_idx < t->dl.vis_count)
            open_new_tab(ui, t->dl.all[t->dl.vis[t->focus_idx]].full_path);
        break;
    case CTX_ACT_OPEN_WITH_OTHER:
        if (t->focus_idx >= 0 && (size_t)t->focus_idx < t->dl.vis_count) {
            open_app_chooser(ui, t->dl.all[t->dl.vis[t->focus_idx]].mime, false, true);
        }
        break;
    case CTX_ACT_GO_TARGET:
        if (t->focus_idx >= 0 && (size_t)t->focus_idx < t->dl.vis_count) {
            go_to_symlink_target(ui, t->dl.all[t->dl.vis[t->focus_idx]].full_path);
        }
        break;
    case CTX_ACT_PIN_PLACE:
        if (t->focus_idx >= 0 && (size_t)t->focus_idx < t->dl.vis_count) {
            if (places_add_bookmark(&ui->places, t->dl.all[t->dl.vis[t->focus_idx]].full_path))
                show_toast(ui, "Pinned to Places", false);
        }
        break;
    case CTX_ACT_UNPIN_PLACE:
        if (places_remove_bookmark(&ui->places, ui->ctx_target_place))
            show_toast(ui, "Unpinned from Places", false);
        break;
    case CTX_ACT_CUT:    do_copy_or_cut(ui, true); break;
    case CTX_ACT_COPY:   do_copy_or_cut(ui, false); break;
    case CTX_ACT_PASTE:  do_paste(ui, NULL); break;
    case CTX_ACT_RENAME: start_inline_rename(ui); break;
    case CTX_ACT_NEW_FOLDER:
        ui->overlay = OVERLAY_NEW_FOLDER;
        te_clear(&ui->modal_te);
        break;
    case CTX_ACT_NEW_FILE:
        ui->overlay = OVERLAY_NEW_FILE;
        te_clear(&ui->modal_te);
        break;
    case CTX_ACT_EXTRACT: {
        char **p = NULL;
        int n = collect_selected_paths(t, &p, false);
        if (n > 0) ops_start(ui->ops, OP_EXTRACT, p, n, t->dl.path);
        free_paths(p, n);
        break;
    }
    case CTX_ACT_ARC_EXTRACT_SEL:
        if (t->arc) {
            char **p = NULL;
            int n = collect_selected_paths(t, &p, false);
            if (n > 0) {
                ops_start_arc(ui->ops, OP_ARC_EXTRACT_SEL, arc_path(t->arc), t->arc_subpath,
                              t->arc_pass, p, n, t->arc_parent_dir[0] ? t->arc_parent_dir : "/");
            }
            free_paths(p, n);
        }
        break;
    case CTX_ACT_ARC_EXTRACT_ALL:
        if (t->arc) {
            char *p[1] = { (char *)arc_path(t->arc) };
            ops_start(ui->ops, OP_EXTRACT, p, 1, t->arc_parent_dir[0] ? t->arc_parent_dir : "/");
        }
        break;
    case CTX_ACT_ARC_ADD:
        arc_start_picker(ui, 1);
        break;
    case CTX_ACT_ARC_DELETE:
        do_request_delete_perm(ui);
        break;
    case CTX_ACT_COMPRESS_ZIP:
    case CTX_ACT_COMPRESS_TARZST: {
        char **p = NULL;
        int n = collect_selected_paths(t, &p, false);
        if (n > 0) {
            ops_start(ui->ops, act == CTX_ACT_COMPRESS_ZIP ? OP_COMPRESS_ZIP : OP_COMPRESS_TARZST,
                      p, n, t->dl.path);
        }
        free_paths(p, n);
        break;
    }
    case CTX_ACT_TRASH: do_trash_selected(ui); break;
    case CTX_ACT_DELETE_PERM: do_request_delete_perm(ui); break;
    case CTX_ACT_RESTORE: {
        char **p = NULL;
        int n = collect_selected_paths(t, &p, true);
        if (n > 0) ops_start(ui->ops, OP_RESTORE_TRASH, p, n, NULL);
        free_paths(p, n);
        break;
    }
    case CTX_ACT_EMPTY_TRASH: ui->overlay = OVERLAY_CONFIRM_EMPTY_TRASH; break;
    case CTX_ACT_COPY_PATH:
        if (t->focus_idx >= 0 && (size_t)t->focus_idx < t->dl.vis_count)
            wl_win_set_clipboard_text(ui->win, t->dl.all[t->dl.vis[t->focus_idx]].full_path);
        else wl_win_set_clipboard_text(ui->win, t->dl.path);
        show_toast(ui, "Path copied", false);
        break;
    case CTX_ACT_SEND_PHONE: {
        char **p = NULL;
        int n = collect_selected_paths(t, &p, false);
        if (n > 0) {
            pid_t pid = fork();
            if (pid == 0) {
                setsid();
                int dn = open("/dev/null", O_RDWR);
                if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
                pid_t p2 = fork();
                if (p2 == 0) {
                    char **av = calloc((size_t)n + 3, sizeof(char *));
                    if (av) {
                        const char *home = getenv("HOME");
                        char ctl_bin[PATH_MAX];
                        snprintf(ctl_bin, sizeof(ctl_bin), "%.3900s/.local/bin/wllink-ctl", home ? home : "");
                        av[0] = ctl_bin;
                        av[1] = "send";
                        for (int k = 0; k < n; k++) av[2 + k] = p[k];
                        execv(ctl_bin, av);
                    }
                    _exit(127);
                }
                _exit(0);
            } else if (pid > 0) {
                waitpid(pid, NULL, WNOHANG);
            }
            show_toast(ui, n == 1 ? "Sending to phone\xe2\x80\xa6" : "Sending files to phone\xe2\x80\xa6", false);
        }
        free_paths(p, n);
        break;
    }
    case CTX_ACT_OPEN_TERM:
        if (t->focus_idx >= 0 && (size_t)t->focus_idx < t->dl.vis_count &&
            t->dl.all[t->dl.vis[t->focus_idx]].is_dir) {
            mime_open_terminal(t->dl.all[t->dl.vis[t->focus_idx]].full_path);
        } else {
            mime_open_terminal(t->dl.is_trash ? getenv("HOME") : t->dl.path);
        }
        break;
    case CTX_ACT_PROPS: open_properties(ui); break;
    default: break;
    }
    request_redraw(ui);
}

/* ---------- Header Right Layout & Breadcrumb Parsing ---------- */

static const char *sort_label(SortMode m) {
    switch (m) {
    case SORT_NAME:     return "Name";
    case SORT_MODIFIED: return "Modified";
    case SORT_SIZE:     return "Size";
    case SORT_TYPE:     return "Type";
    }
    return "Name";
}

typedef struct {
    double extra_x0, extra_x1;
    int extra_id; /* 0=none, 7=settings, 8=chooser_mkdir */
    double list_x0, list_x1;
    double grid_x0, grid_x1;
    double sort_x0, sort_x1;
    double right_limit;
} HdrRightLayout;

static HdrRightLayout header_right_layout(AppUI *ui, cairo_t *cr) {
    HdrRightLayout l = {0};
    Tab *t = cur_tab(ui);
    double rx = (double)ui->win_w - 14.0;
    double bw = 28.0;

    if (!ui->is_chooser && !ui->is_archive_win) {
        l.extra_id = 7;
        l.extra_x0 = rx - bw;
        l.extra_x1 = rx;
        rx -= bw + 6.0;
    } else if (ui->is_chooser && (ui->chooser.mode == CHOOSER_SAVE || ui->chooser.mode == CHOOSER_OPEN_DIR)) {
        l.extra_id = 8;
        l.extra_x0 = rx - bw;
        l.extra_x1 = rx;
        rx -= bw + 6.0;
    }

    l.list_x0 = rx - bw;
    l.list_x1 = rx;
    rx -= bw + 4.0;

    l.grid_x0 = rx - bw;
    l.grid_x1 = rx;
    rx -= bw + 12.0;

    const char *sl = sort_label(t->dl.sort_mode);
    double sw = cr ? cr_text_width(&ui->r, cr, 12.0, false, sl) : (double)strlen(sl) * 7.2;
    double sort_w = sw + 22.0;
    l.sort_x0 = rx - sort_w;
    l.sort_x1 = rx;
    l.right_limit = l.sort_x0 - 14.0;
    return l;
}

typedef struct {
    char label[128];
    char full_path[PATH_MAX];
    double x, w;
} Crumb;

static int build_crumbs(AppUI *ui, cairo_t *cr, const Tab *t, Crumb *out, int max_c) {
    int n = 0;
    if (t->arc) {
        const char *ap = arc_path(t->arc);
        const char *base = strrchr(ap, '/');
        base = (base && base[1]) ? base + 1 : ap;
        snprintf(out[n].label, sizeof(out[n].label), "%.127s", base);
        snprintf(out[n].full_path, sizeof(out[n].full_path), "arc:%.4000s", ap);
        n++;
        const char *p = t->arc_subpath;
        char acc[PATH_MAX] = {0};
        while (*p && n < max_c) {
            const char *sl = strchr(p, '/');
            size_t len = sl ? (size_t)(sl - p) : strlen(p);
            if (len > 0) {
                size_t cl = len < sizeof(out[n].label) - 1 ? len : sizeof(out[n].label) - 1;
                memcpy(out[n].label, p, cl);
                out[n].label[cl] = '\0';
                if (!acc[0]) snprintf(acc, sizeof(acc), "%s", out[n].label);
                else {
                    char tmp[PATH_MAX];
                    snprintf(tmp, sizeof(tmp), "%.3800s/%s", acc, out[n].label);
                    snprintf(acc, sizeof(acc), "%s", tmp);
                }
                snprintf(out[n].full_path, sizeof(out[n].full_path), "arc:%.2000s::%.2000s", ap, acc);
                n++;
            }
            if (!sl) break;
            p = sl + 1;
        }
    } else if (t->dl.is_trash) {
        snprintf(out[0].label, sizeof(out[0].label), "Trash");
        snprintf(out[0].full_path, sizeof(out[0].full_path), "trash:/");
        n = 1;
    } else {
        const char *home = getenv("HOME");
        size_t hl = home ? strlen(home) : 0;
        const char *p = t->dl.path;
        char acc[PATH_MAX] = {0};

        if (home && strncmp(p, home, hl) == 0 && (p[hl] == '/' || p[hl] == '\0')) {
            snprintf(out[n].label, sizeof(out[n].label), "Home");
            snprintf(out[n].full_path, sizeof(out[n].full_path), "%s", home);
            snprintf(acc, sizeof(acc), "%s", home);
            n++;
            p += hl;
            while (*p == '/') p++;
        } else {
            snprintf(out[n].label, sizeof(out[n].label), "Root");
            snprintf(out[n].full_path, sizeof(out[n].full_path), "/");
            snprintf(acc, sizeof(acc), "/");
            n++;
            while (*p == '/') p++;
        }

        while (*p && n < max_c) {
            const char *sl = strchr(p, '/');
            size_t len = sl ? (size_t)(sl - p) : strlen(p);
            if (len > 0) {
                size_t cl = len < sizeof(out[n].label) - 1 ? len : sizeof(out[n].label) - 1;
                memcpy(out[n].label, p, cl);
                out[n].label[cl] = '\0';
                if (strcmp(acc, "/") == 0) snprintf(acc, sizeof(acc), "/%s", out[n].label);
                else {
                    char tmp[PATH_MAX];
                    snprintf(tmp, sizeof(tmp), "%.3800s/%s", acc, out[n].label);
                    snprintf(acc, sizeof(acc), "%s", tmp);
                }
                snprintf(out[n].full_path, sizeof(out[n].full_path), "%s", acc);
                n++;
            }
            if (!sl) break;
            p = sl + 1;
        }
    }

    double bx0 = ui->is_archive_win ? 104.0 : (ui->sidebar_w + 18.0);
    double max_x = header_right_layout(ui, cr).right_limit;
    for (;;) {
        double bx = bx0;
        for (int i = 0; i < n; i++) {
            bool last = (i == n - 1);
            double tw = cr ? cr_text_width(&ui->r, cr, 13.0, last, out[i].label) : (double)strlen(out[i].label) * 7.8;
            out[i].x = bx;
            out[i].w = tw + 8.0;
            bx += out[i].w + (last ? 0.0 : 12.0);
        }
        /* Keep the current (rightmost) folder always visible by collapsing leading crumbs into "…" */
        if (n <= 2 || max_x <= bx0 + 80.0 || out[n - 1].x + out[n - 1].w <= max_x) break;
        if (strcmp(out[0].label, "\xe2\x80\xa6") == 0) {
            /* Collapse out[1] into out[0] */
            snprintf(out[0].full_path, sizeof(out[0].full_path), "%s", out[1].full_path);
            memmove(&out[1], &out[2], (size_t)(n - 2) * sizeof(Crumb));
            n--;
        } else {
            snprintf(out[0].label, sizeof(out[0].label), "\xe2\x80\xa6");
            /* out[0].full_path stays pointing to dropped ancestor */
            if (n > 2) {
                snprintf(out[0].full_path, sizeof(out[0].full_path), "%s", out[1].full_path);
                memmove(&out[1], &out[2], (size_t)(n - 2) * sizeof(Crumb));
                n--;
            }
        }
    }
    return n;
}

/* ---------- Drawing ---------- */

static void format_compact_free(uint64_t bytes, char *out, size_t out_sz) {
    if (bytes == 0) { out[0] = '\0'; return; }
    double gb = (double)bytes / (1024.0 * 1024.0 * 1024.0);
    if (gb >= 100.0) snprintf(out, out_sz, "%.0fG", gb);
    else if (gb >= 1.0) snprintf(out, out_sz, "%.1fG", gb);
    else snprintf(out, out_sz, "%.0fM", (double)bytes / (1024.0 * 1024.0));
}

static void draw_header(AppUI *ui, cairo_t *cr) {
    Theme *th = &ui->r.theme;
    Tab *t = cur_tab(ui);
    double w = (double)ui->win_w;
    double hh = HEADER_H;
    double cy = hh * 0.5;

    bool can_back = (t->hist_pos > 0);
    bool can_fwd = (t->hist_pos + 1 < t->hist_count);
    bool can_up = t->arc ? (ui->is_archive_win ? (t->arc_subpath[0] != '\0') : true)
                         : (!t->dl.is_trash && strcmp(t->dl.path, "/") != 0);

    double nav_x[3] = { 24.0, 52.0, 80.0 };
    bool nav_en[3] = { can_back, can_fwd, can_up };
    VecGlyph nav_g[3] = { GLYPH_BACK, GLYPH_FORWARD, GLYPH_UP };
    for (int i = 0; i < 3; i++) {
        if (nav_en[i] && ui->hover_hdr_btn == i + 1) {
            cr_fill_rounded(cr, nav_x[i] - 12, cy - 13, 24, 26, th->inner_radius, th->surface_hover);
        }
        Color c = nav_en[i] ? (ui->hover_hdr_btn == i + 1 ? th->fg_bright : th->fg)
                            : (Color){ th->muted.r, th->muted.g, th->muted.b, 0.38 };
        cr_draw_glyph(cr, nav_g[i], nav_x[i], cy, 13.0, c);
    }

    HdrRightLayout hl = header_right_layout(ui, cr);
    double bw = 28.0, bh = 26.0, by = (hh - bh) * 0.5;

    if (hl.extra_id == 7) {
        bool act = (ui->overlay == OVERLAY_SETTINGS || ui->hover_hdr_btn == 7);
        if (act) cr_fill_rounded(cr, hl.extra_x0, by, bw, bh, th->inner_radius, th->surface_hover);
        cr_draw_glyph(cr, GLYPH_GEAR, hl.extra_x0 + bw * 0.5, cy, 13.0, act ? th->fg_bright : th->muted);
    } else if (hl.extra_id == 8) {
        bool act = (ui->hover_hdr_btn == 8);
        if (act) cr_fill_rounded(cr, hl.extra_x0, by, bw, bh, th->inner_radius, th->surface_hover);
        cr_draw_glyph(cr, GLYPH_PLUS, hl.extra_x0 + bw * 0.5, cy, 12.0, act ? th->fg_bright : th->muted);
    }

    if (ui->list_mode || ui->hover_hdr_btn == 6) {
        cr_fill_rounded(cr, hl.list_x0, by, bw, bh, th->inner_radius, th->surface_hover);
    }
    cr_draw_glyph(cr, GLYPH_LIST, hl.list_x0 + bw * 0.5, cy, 13.0, ui->list_mode ? th->fg_bright : th->muted);

    if (!ui->list_mode || ui->hover_hdr_btn == 5) {
        cr_fill_rounded(cr, hl.grid_x0, by, bw, bh, th->inner_radius, th->surface_hover);
    }
    cr_draw_glyph(cr, GLYPH_GRID, hl.grid_x0 + bw * 0.5, cy, 12.0, !ui->list_mode ? th->fg_bright : th->muted);

    const char *sl = sort_label(t->dl.sort_mode);
    double sort_w = hl.sort_x1 - hl.sort_x0;
    if (ui->hover_hdr_btn == 4 || ui->overlay == OVERLAY_SORT) {
        cr_fill_rounded(cr, hl.sort_x0, by, sort_w, bh, th->inner_radius, th->surface_hover);
    }
    cr_draw_text(&ui->r, cr, hl.sort_x0 + 6, cy, sort_w - 18, 12.0, false,
                 (ui->overlay == OVERLAY_SORT || ui->hover_hdr_btn == 4) ? th->fg_bright : th->fg,
                 ALIGN_LEFT, sl);
    cr_draw_glyph(cr, GLYPH_CHEVRON_DOWN, hl.sort_x1 - 8, cy, 9.0, th->muted);

    double bx0 = ui->is_archive_win ? 100.0 : (ui->sidebar_w + 14.0);
    if (ui->editing_path && !ui->is_archive_win) {
        double ew = hl.right_limit - bx0;
        if (ew > 80.0) {
            cr_fill_rounded(cr, bx0, by, ew, bh, th->inner_radius, th->surface);
            cr_stroke_rounded(cr, bx0, by, ew, bh, th->inner_radius, 1.0, th->border_hover);
            te_draw(&ui->path_te, &ui->r, cr, bx0, by, ew, bh, 12.5, false, true);
        }
    } else {
        Crumb crumbs[16];
        int nc = build_crumbs(ui, cr, t, crumbs, 16);
        cairo_save(cr);
        cairo_rectangle(cr, bx0, 0, hl.right_limit - bx0 > 0 ? hl.right_limit - bx0 : 0, hh);
        cairo_clip(cr);
        for (int i = 0; i < nc; i++) {
            bool last = (i == nc - 1);
            if (ui->hover_crumb == i && !last) {
                cr_fill_rounded(cr, crumbs[i].x - 4, by, crumbs[i].w, bh, th->inner_radius, th->surface_hover);
            }
            cr_draw_text(&ui->r, cr, crumbs[i].x, cy, crumbs[i].w, 13.0, last,
                         last ? th->fg_bright : (ui->hover_crumb == i ? th->fg : th->muted),
                         ALIGN_LEFT, crumbs[i].label);
            if (!last) {
                cr_draw_glyph(cr, GLYPH_CHEVRON_RIGHT, crumbs[i].x + crumbs[i].w + 2, cy, 9.0, th->muted);
            }
        }
        cairo_restore(cr);
    }

    cr_hline(cr, 0, w, hh, th->border);
}

static void draw_tabbar(AppUI *ui, cairo_t *cr) {
    if (ui->is_chooser || ui->is_archive_win || ui->tab_count < 2) return;
    Theme *th = &ui->r.theme;
    double y = HEADER_H;
    double x = 10.0;
    double tw = fmin(164.0, ((double)ui->win_w - 54.0) / (double)ui->tab_count - 4.0);
    if (tw < 84.0) tw = 84.0;

    for (int i = 0; i < ui->tab_count; i++) {
        bool act = (i == ui->active_tab);
        bool hov = (i == ui->hover_tab);
        if (act || hov) {
            cr_fill_rounded(cr, x, y + 4, tw, TABBAR_H - 8, th->inner_radius,
                            act ? th->surface_hover : th->surface);
        }
        const char *lbl = "Trash";
        if (!ui->tabs[i].dl.is_trash) {
            const char *home = getenv("HOME");
            if (home && strcmp(ui->tabs[i].dl.path, home) == 0) lbl = "Home";
            else {
                const char *b = strrchr(ui->tabs[i].dl.path, '/');
                lbl = (b && b[1]) ? b + 1 : "Root";
            }
        }
        cr_draw_text(&ui->r, cr, x + 10, y + TABBAR_H * 0.5, tw - 30, 12.0, act,
                     act ? th->fg_bright : (hov ? th->fg : th->muted), ALIGN_LEFT, lbl);
        if (act || hov) {
            cr_draw_glyph(cr, GLYPH_CLOSE, x + tw - 14, y + TABBAR_H * 0.5, 8.5,
                          (hov && ui->hover_tab_close) ? th->fg_bright : th->muted);
        }
        x += tw + 4.0;
    }

    if (ui->tab_count < MAX_TABS) {
        if (ui->hover_tab_add) {
            cr_fill_rounded(cr, x, y + 4, 26, TABBAR_H - 8, th->inner_radius, th->surface_hover);
        }
        cr_draw_glyph(cr, GLYPH_PLUS, x + 13, y + TABBAR_H * 0.5, 10.5,
                      ui->hover_tab_add ? th->fg_bright : th->muted);
    }
    cr_hline(cr, 0, (double)ui->win_w, y + TABBAR_H, th->border);
}

static void draw_sidebar(AppUI *ui, cairo_t *cr) {
    if (ui->is_archive_win) return;
    Theme *th = &ui->r.theme;
    Tab *t = cur_tab(ui);
    double top = body_top_y(ui);
    double bot = body_bot_y(ui);
    double sw = ui->sidebar_w;

    cairo_save(cr);
    cairo_rectangle(cr, 0, top, sw, bot - top);
    cairo_clip(cr);

    double y = top + 12.0 - ui->sidebar_scroll_y;
    cr_draw_text(&ui->r, cr, 14, y + 8, sw - 28, 11.0, false, th->muted, ALIGN_LEFT, "Places");
    y += 22.0;

    bool dnd_hit_place = false;
    for (int i = 0; i < ui->places.count; i++) {
        PlaceItem *pl = &ui->places.items[i];
        bool act = (pl->is_trash && t->dl.is_trash) ||
                   (!pl->is_trash && !t->dl.is_trash && strcmp(pl->path, t->dl.path) == 0);
        bool hov = (ui->hover_place == i);
        bool dnd_tgt = ui->dnd_hovering && ui->dnd_hx < sw && ui->dnd_hy >= y && ui->dnd_hy < y + 28.0;
        if (dnd_tgt) dnd_hit_place = true;

        if (act || hov || dnd_tgt) {
            cr_fill_rounded(cr, 8, y, sw - 16, 28, th->inner_radius,
                            (act || dnd_tgt) ? th->surface_hover : th->surface);
            if (dnd_tgt) cr_stroke_rounded(cr, 8, y, sw - 16, 28, th->inner_radius, 1.0, th->accent);
        }
        cr_draw_glyph(cr, pl->glyph, 24, y + 14, 13.0, act ? th->fg_bright : th->muted);
        cr_draw_text(&ui->r, cr, 38, y + 14, sw - 50, 12.5, act,
                     act ? th->fg_bright : th->fg, ALIGN_LEFT, pl->title);
        y += 30.0;
    }

    /* Crisp 1px rose drop-to-pin cue when dragging over the Places bottom zone */
    if (ui->dnd_hovering && ui->dnd_hx < sw && !dnd_hit_place && ui->dnd_hy >= top && ui->dnd_hy <= y + 16.0) {
        cr_hline(cr, 12, sw - 12, y + 2.0, th->accent);
    }

    int ndev = udisks_count(ui->udisks);
    if (ndev > 0) {
        y += 8.0;
        cr_hline(cr, 0, sw, y, th->border);
        y += 14.0;
        cr_draw_text(&ui->r, cr, 14, y + 8, sw - 28, 11.0, false, th->muted, ALIGN_LEFT, "Devices");
        y += 22.0;

        for (int i = 0; i < ndev; i++) {
            const UdisksDev *d = udisks_get(ui->udisks, i);
            bool act = d->is_mounted && !t->dl.is_trash && strcmp(d->mount_point, t->dl.path) == 0;
            bool hov = (ui->hover_dev == i);
            if (act || hov) {
                cr_fill_rounded(cr, 8, y, sw - 16, 28, th->inner_radius,
                                act ? th->surface_hover : th->surface);
            }
            if (d->is_mounted) {
                cr_set_color(cr, th->fg_bright);
                cairo_arc(cr, 22, y + 14, 2.7, 0, 2 * M_PI);
                cairo_fill(cr);
            } else if (d->is_encrypted && !d->is_unlocked) {
                cr_draw_glyph(cr, GLYPH_LOCK, 22, y + 14, 12.0, th->muted);
            } else {
                cr_draw_glyph(cr, GLYPH_DRIVE, 22, y + 14, 12.5, th->muted);
            }

            char free_lbl[24] = {0};
            if (d->is_mounted && d->avail_bytes > 0) format_compact_free(d->avail_bytes, free_lbl, sizeof(free_lbl));

            double right_pad = 14.0;
            if (d->is_mounted && !d->is_root) {
                cr_draw_glyph(cr, GLYPH_EJECT, sw - 20, y + 14, 10.5,
                              (hov && ui->hover_dev_eject) ? th->fg_bright : th->muted);
                right_pad = 34.0;
            }
            if (free_lbl[0] && (d->is_root || !hov)) {
                double fw = cr_text_width(&ui->r, cr, 11.0, false, free_lbl);
                cr_draw_text(&ui->r, cr, sw - right_pad - fw, y + 14, fw + 2, 11.0, false, th->muted, ALIGN_RIGHT, free_lbl);
                right_pad += fw + 8.0;
            }
            cr_draw_text(&ui->r, cr, 34, y + 14, sw - 34.0 - right_pad, 12.5, act,
                         d->is_mounted ? th->fg_bright : th->muted, ALIGN_LEFT, d->display_name);
            y += 30.0;
        }
    }

    cairo_restore(cr);
    cr_vline(cr, sw, top, bot, ui->hover_split || ui->resizing_sidebar ? th->border_hover : th->border);
}

static void draw_archive_bar(AppUI *ui, cairo_t *cr) {
    memset(ui->arc_btns, 0, sizeof(ui->arc_btns));
    if (!has_arc_bar(ui)) return;

    Theme *th = &ui->r.theme;
    Tab *t = cur_tab(ui);
    double vx = vp_x(ui);
    double y = body_top_y(ui);
    double w = (double)ui->win_w;
    double cy = y + ARCBAR_H * 0.5;

    bool wr = arc_is_writable(t->arc);
    int sel = count_selected(t);

    /* Right-aligned quiet flat actions (zero pill borders, surface_hover on hover) */
    double rx = w - 12.0;
    double by = y + (ARCBAR_H - 24.0) * 0.5;
    double bh = 24.0;

    struct { int id; const char *lbl; bool show; bool danger; bool emph; } acts[4] = {
        { 1, sel > 0 ? "Extract Selected" : "Extract Here", true, false, true },
        { 2, "Extract To\xe2\x80\xa6", true, false, false },
        { 3, "Add Files", wr, false, false },
        { 4, "Delete", wr && sel > 0, true, false },
    };

    /* Place right-to-left: Extract Here/Selected rightmost, then Extract To..., Add Files, Delete */
    for (int i = 0; i < 4; i++) {
        ui->arc_btns[i].id = acts[i].id;
        ui->arc_btns[i].visible = acts[i].show;
        if (!acts[i].show) continue;
        double tw = cr_text_width(&ui->r, cr, 12.0, acts[i].emph, acts[i].lbl);
        double bw = tw + 16.0;
        double bx = rx - bw;
        ui->arc_btns[i].x = bx;
        ui->arc_btns[i].y = by;
        ui->arc_btns[i].w = bw;
        ui->arc_btns[i].h = bh;

        bool hov = (ui->hover_arc_btn == acts[i].id);
        if (hov) cr_fill_rounded(cr, bx, by, bw, bh, th->inner_radius, th->surface_hover);
        Color tc = acts[i].danger ? th->danger : (hov || acts[i].emph ? th->fg_bright : th->fg);
        cr_draw_text(&ui->r, cr, bx, cy, bw, 12.0, acts[i].emph, tc, ALIGN_CENTER, acts[i].lbl);
        rx = bx - 4.0;
    }

    /* Left metadata: ZIP · 18 files · 4.2 MiB (or read-only) */
    char sz[32], meta[160];
    fs_format_size((off_t)arc_total_bytes(t->arc), sz, sizeof(sz));
    size_t nfiles = arc_total_entries(t->arc);
    if (wr) {
        snprintf(meta, sizeof(meta), "%s  \xc2\xb7  %zu file%s  \xc2\xb7  %s",
                 arc_format_tag(t->arc), nfiles, nfiles == 1 ? "" : "s", sz);
    } else {
        snprintf(meta, sizeof(meta), "%s  \xc2\xb7  %zu file%s  \xc2\xb7  %s  \xc2\xb7  read-only",
                 arc_format_tag(t->arc), nfiles, nfiles == 1 ? "" : "s", sz);
    }
    cr_draw_glyph(cr, GLYPH_ARCHIVE, vx + 22.0, cy, 12.5, th->muted);
    double max_meta = rx - (vx + 38.0);
    if (max_meta > 40.0) {
        cr_draw_text(&ui->r, cr, vx + 36.0, cy, max_meta, 11.5, false, th->muted, ALIGN_LEFT, meta);
    }
    cr_hline(cr, vx, w, y + ARCBAR_H, th->border);
}

static void draw_viewport(AppUI *ui, cairo_t *cr) {
    Theme *th = &ui->r.theme;
    Tab *t = cur_tab(ui);
    double vx = vp_x(ui), vy = vp_y(ui), vw = vp_w(ui), vh = vp_h(ui);

    if (ui->list_mode) {
        double ch_y = body_top_y(ui) + (has_arc_bar(ui) ? ARCBAR_H : 0.0);
        double mod_w = 132.0, sz_w = 104.0;
        double name_x = list_name_x(ui);
        double sz_x = (double)ui->win_w - 18.0 - mod_w - sz_w;
        double mod_x = (double)ui->win_w - 18.0 - mod_w;

        cr_draw_text(&ui->r, cr, name_x, ch_y + 15, 200, 11.0, t->dl.sort_mode == SORT_NAME,
                     t->dl.sort_mode == SORT_NAME ? th->fg : th->muted, ALIGN_LEFT, "Name");
        cr_draw_text(&ui->r, cr, sz_x, ch_y + 15, sz_w, 11.0, t->dl.sort_mode == SORT_SIZE,
                     t->dl.sort_mode == SORT_SIZE ? th->fg : th->muted, ALIGN_RIGHT, "Size");
        cr_draw_text(&ui->r, cr, mod_x, ch_y + 15, mod_w, 11.0, t->dl.sort_mode == SORT_MODIFIED,
                     t->dl.sort_mode == SORT_MODIFIED ? th->fg : th->muted, ALIGN_RIGHT,
                     t->dl.is_trash ? "Deleted" : "Modified");
        cr_hline(cr, vx, (double)ui->win_w, ch_y + COLHDR_H, th->border);
    }

    cairo_save(cr);
    cairo_rectangle(cr, vx, vy, vw, vh);
    cairo_clip(cr);

    if (t->dl.vis_count == 0) {
        const char *empty = t->arc ? "Archive folder is empty"
                            : (t->dl.is_trash ? "Trash is empty"
                            : (t->dl.filter[0] ? "No matching items" : "Folder is empty"));
        cr_draw_text(&ui->r, cr, vx, vy + vh * 0.45, vw, 13.0, false, th->muted, ALIGN_CENTER, empty);
        cairo_restore(cr);
        return;
    }

    int ico_logical = ui->list_mode ? ui->list_icon_sz : ui->grid_icon_sz;
    int ico_px = (int)lround((double)ico_logical * ui->scale);

    double mod_w = 132.0, sz_w = 104.0;
    double name_x = list_name_x(ui);
    double sz_x = (double)ui->win_w - 18.0 - mod_w - sz_w;
    double mod_x = (double)ui->win_w - 18.0 - mod_w;

    /* O(1) visible index bounds — identical frame cost at 50 or 50,000 files */
    size_t first_idx = 0, last_idx = t->dl.vis_count;
    if (ui->list_mode) {
        double step = list_row_step(ui);
        int r0 = (int)floor((t->scroll_y - 45.0) / step);
        int r1 = (int)ceil((t->scroll_y + vh + 45.0) / step);
        if (r0 < 0) r0 = 0;
        if (r1 < 0) r1 = 0;
        first_idx = (size_t)r0;
        last_idx = (size_t)r1;
    } else {
        GridMetrics gm = grid_metrics(ui);
        int r0 = (int)floor((t->scroll_y - gm.pad_y - 40.0) / gm.row_step);
        int r1 = (int)ceil((t->scroll_y + vh - gm.pad_y + 40.0) / gm.row_step);
        if (r0 < 0) r0 = 0;
        if (r1 < 0) r1 = 0;
        first_idx = (size_t)r0 * (size_t)gm.cols;
        last_idx = (size_t)(r1 + 1) * (size_t)gm.cols;
    }
    if (first_idx > t->dl.vis_count) first_idx = t->dl.vis_count;
    if (last_idx > t->dl.vis_count) last_idx = t->dl.vis_count;

    for (size_t i = first_idx; i < last_idx; i++) {
        double rx, ry, rw, rh;
        item_rect(ui, t, (int)i, &rx, &ry, &rw, &rh);
        if (ry + rh < vy - 40.0 || ry > vy + vh + 40.0) continue;

        FileEntry *e = &t->dl.all[t->dl.vis[i]];
        bool sel = e->selected;
        bool hov = ((int)i == ui->hover_item);
        bool cut = !t->arc && is_path_cut(ui, e->full_path);
        bool hid = e->is_hidden;
        double icon_alpha = (cut && hid) ? 0.35 : (cut ? 0.45 : (hid ? 0.55 : 1.0));
        bool dnd_folder = ui->dnd_hovering && e->is_dir && !t->arc &&
                          ui->dnd_hx >= rx && ui->dnd_hx <= rx + rw &&
                          ui->dnd_hy >= ry && ui->dnd_hy <= ry + rh;

        if (sel || hov || dnd_folder) {
            cr_fill_rounded(cr, rx, ry, rw, rh, ui->list_mode ? th->inner_radius : 8.0,
                            (sel || dnd_folder) ? th->surface_hover : th->surface);
            if (dnd_folder) {
                cr_stroke_rounded(cr, rx, ry, rw, rh, ui->list_mode ? th->inner_radius : 8.0, 1.0, th->accent);
            } else if (sel && !ui->list_mode) {
                cr_stroke_rounded(cr, rx, ry, rw, rh, 8.0, 1.0, th->border);
            }
        }

        cairo_surface_t *thumb = NULL;
        bool want_thumb = (!ui->list_mode || ui->list_icon_sz >= 24);
        if (want_thumb && !t->arc && !e->is_dir && thumbs_supported_mime(e->mime)) {
            int prio = (int)fabs((ry + rh * 0.5) - (vy + vh * 0.5));
            thumb = thumbs_get_or_request(ui->thumbs, e->full_path, e->mime, e->size, e->mtime, ico_px, prio);
        }
        cairo_surface_t *ico = thumb ? thumb : icons_get(ui->icons, e->icon_name, ico_px);

        Color nc = (e->is_dir || sel) ? th->fg_bright : th->fg;
        if (hid && !sel) nc = th->muted;
        else if (hid && sel) nc = th->fg;
        if (cut) nc.a = 0.45;
        if (e->is_broken_link) nc = th->danger;

        if (ui->list_mode) {
            if (ico) {
                int sw = cairo_image_surface_get_width(ico);
                int sh = cairo_image_surface_get_height(ico);
                double dw = (double)sw / ui->scale;
                double dh = (double)sh / ui->scale;
                double ix = floor(vx + 16.0 + ((double)ico_logical - dw) * 0.5);
                double iy = floor(ry + (rh - dh) * 0.5);
                if (thumb) {
                    cairo_save(cr);
                    cr_rounded_rect(cr, ix, iy, dw, dh, 3.0);
                    cairo_clip(cr);
                    cr_blit_surface_exact(cr, ico, ix, iy, ui->scale, icon_alpha);
                    cairo_restore(cr);
                    cr_stroke_rounded(cr, ix, iy, dw, dh, 3.0, 1.0, th->border);
                } else {
                    cr_blit_surface_exact(cr, ico, ix, iy, ui->scale, icon_alpha);
                }
            }
            if (ui->renaming && ui->rename_idx == (int)i) {
                double ew = sz_x - name_x - 20.0;
                double eh = fmin(rh - 6.0, 26.0);
                double ey = ry + (rh - eh) * 0.5;
                cr_fill_rounded(cr, name_x - 4, ey, ew, eh, 4.0, th->bg);
                cr_stroke_rounded(cr, name_x - 4, ey, ew, eh, 4.0, 1.0, th->border_hover);
                te_draw(&ui->rename_te, &ui->r, cr, name_x - 4, ey, ew, eh, 12.5, false, true);
            } else {
                bool name_bold = (e->is_dir && !hid) || sel;
                double avail_name = sz_x - name_x - (e->is_symlink ? 32.0 : 16.0);
                cr_draw_text(&ui->r, cr, name_x, ry + rh * 0.5, avail_name, 12.5,
                             name_bold, nc, ALIGN_LEFT, e->name);
                if (e->is_symlink) {
                    double nw = cr_text_width(&ui->r, cr, 12.5, name_bold, e->name);
                    if (nw > avail_name) nw = avail_name;
                    cr_draw_glyph(cr, GLYPH_SYMLINK, name_x + nw + 10.0, ry + rh * 0.5, 10.5,
                                  e->is_broken_link ? th->danger : th->muted);
                }
            }

            char sz_buf[32], tm_buf[32];
            if (e->is_dir) snprintf(sz_buf, sizeof(sz_buf), "\xe2\x80\x94");
            else fs_format_size(e->size, sz_buf, sizeof(sz_buf));
            fs_format_time(e->mtime, tm_buf, sizeof(tm_buf));
            cr_draw_text(&ui->r, cr, sz_x, ry + rh * 0.5, sz_w, 12.0, false, th->muted, ALIGN_RIGHT, sz_buf);
            cr_draw_text(&ui->r, cr, mod_x, ry + rh * 0.5, mod_w, 12.0, false, th->muted, ALIGN_RIGHT, tm_buf);
        } else {
            double ix = floor(rx + (rw - (double)ico_logical) * 0.5);
            double iy = floor(ry + 10.0);
            double dw = (double)ico_logical, dh = (double)ico_logical;
            if (ico) {
                int sw = cairo_image_surface_get_width(ico);
                int sh = cairo_image_surface_get_height(ico);
                dw = (double)sw / ui->scale;
                dh = (double)sh / ui->scale;
                ix = floor(rx + (rw - dw) * 0.5);
                iy = floor(ry + 10.0 + ((double)ico_logical - dh) * 0.5);

                if (thumb) {
                    cairo_save(cr);
                    cr_rounded_rect(cr, ix, iy, dw, dh, 4.0);
                    cairo_clip(cr);
                    cr_blit_surface_exact(cr, ico, ix, iy, ui->scale, icon_alpha);
                    cairo_restore(cr);
                    cr_stroke_rounded(cr, ix, iy, dw, dh, 4.0, 1.0, th->border);
                } else {
                    cr_blit_surface_exact(cr, ico, ix, iy, ui->scale, icon_alpha);
                }
            }
            if (e->is_symlink) {
                double bx = floor(ix + dw - 15.0);
                double by = floor(iy + dh - 15.0);
                cr_fill_rounded(cr, bx, by, 16.0, 16.0, 4.0, th->bg);
                cr_stroke_rounded(cr, bx, by, 16.0, 16.0, 4.0, 1.0,
                                  e->is_broken_link ? th->danger : th->border);
                cr_draw_glyph(cr, GLYPH_SYMLINK, bx + 8.0, by + 8.0, 9.5,
                              e->is_broken_link ? th->danger : th->fg);
            }

            double lbl_y = ry + 10.0 + (double)ico_logical + 15.0;
            if (ui->renaming && ui->rename_idx == (int)i) {
                cr_fill_rounded(cr, rx + 4, lbl_y - 11, rw - 8, 22, 4.0, th->bg);
                cr_stroke_rounded(cr, rx + 4, lbl_y - 11, rw - 8, 22, 4.0, 1.0, th->border_hover);
                te_draw(&ui->rename_te, &ui->r, cr, rx + 4, lbl_y - 11, rw - 8, 22, 11.5, false, true);
            } else {
                cr_draw_text_2line(&ui->r, cr, rx + 6, lbl_y, rw - 12, 12.0, 15.0,
                                   false, nc, ALIGN_CENTER, e->name);
            }
        }
    }

    if (ui->marquee_active) {
        double x1 = fmin(ui->down_x, ui->mx), y1 = fmin(ui->down_y, ui->my);
        double mw = fabs(ui->mx - ui->down_x), mh = fabs(ui->my - ui->down_y);
        cr_set_color_alpha(cr, th->fg_bright, 0.08);
        cairo_rectangle(cr, floor(x1), floor(y1), floor(mw), floor(mh));
        cairo_fill(cr);
        cr_stroke_rounded(cr, x1, y1, mw, mh, 2.0, 1.0, th->border_hover);
    }

    double tot = content_total_h(ui, t);
    if (tot > vh + 1.0) {
        double thumb_h = fmax(28.0, (vh / tot) * (vh - 12.0));
        double max_s = tot - vh;
        double frac = max_s > 0.0 ? t->scroll_y / max_s : 0.0;
        double ty = vy + 6.0 + frac * (vh - 12.0 - thumb_h);
        bool sb_hov = ui->dragging_sb || (ui->mx >= (double)ui->win_w - 12.0 && ui->my >= vy && ui->my < body_bot_y(ui));
        cr_fill_rounded(cr, (double)ui->win_w - (sb_hov ? 7.0 : 6.0), ty, sb_hov ? 4.0 : 3.0, thumb_h,
                        2.0, sb_hov ? th->muted : th->border);
    }

    /* Quiet Dolphin-style type-ahead pill at bottom-right of viewport */
    if (ui->typeahead[0]) {
        double tw = cr_text_width(&ui->r, cr, 12.0, false, ui->typeahead);
        double pw = fmin(220.0, fmax(52.0, tw + 24.0));
        double ph = 26.0;
        double px = floor(vx + vw - pw - 14.0);
        double py = floor(vy + vh - ph - 12.0);
        cr_fill_rounded(cr, px, py, pw, ph, th->inner_radius, th->bg);
        cr_stroke_rounded(cr, px, py, pw, ph, th->inner_radius, 1.0,
                          ui->typeahead_matched ? th->border_hover : th->danger);
        cr_draw_text(&ui->r, cr, px + 10.0, py + ph * 0.5, pw - 22.0, 12.0, false,
                     ui->typeahead_matched ? th->fg_bright : th->danger, ALIGN_LEFT, ui->typeahead);
        double cx = px + 10.0 + fmin(pw - 22.0, tw) + 2.0;
        cr_vline(cr, cx, py + 6.0, py + ph - 6.0, th->muted);
    }

    cairo_restore(cr);
}

static void draw_status_bar(AppUI *ui, cairo_t *cr) {
    if (!has_status_bar(ui)) return;
    Theme *th = &ui->r.theme;
    double w = (double)ui->win_w;
    double y = body_bot_y(ui);
    double cy = y + FOOT_H * 0.5;

    cr_set_color(cr, th->bg);
    cairo_rectangle(cr, 0, y, w, FOOT_H);
    cairo_fill(cr);
    cr_hline(cr, 0, w, y, th->border);

    if (ui->op_prog.active) {
        double frac = 0.0;
        if (ui->op_prog.bytes_total > 0)
            frac = (double)ui->op_prog.bytes_done / (double)ui->op_prog.bytes_total;
        else if (ui->op_prog.items_total > 0)
            frac = (double)ui->op_prog.items_done / (double)ui->op_prog.items_total;
        if (frac > 1.0) frac = 1.0;

        cr_set_color(cr, th->accent);
        cairo_rectangle(cr, 0, y, floor(w * frac), 2.0);
        cairo_fill(cr);

        char left[256], spd[32] = {0};
        if (ui->op_prog.speed_bps > 1024.0) {
            fs_format_size((off_t)ui->op_prog.speed_bps, spd, sizeof(spd));
            snprintf(left, sizeof(left), "%s %d/%d  \xc2\xb7  %s/s",
                     ui->op_prog.label, ui->op_prog.items_done + 1,
                     ui->op_prog.items_total > 0 ? ui->op_prog.items_total : 1, spd);
        } else {
            snprintf(left, sizeof(left), "%s %d/%d",
                     ui->op_prog.label, ui->op_prog.items_done,
                     ui->op_prog.items_total > 0 ? ui->op_prog.items_total : 1);
        }
        cr_draw_text(&ui->r, cr, 14, cy, w - 160, 12.0, false, th->fg, ALIGN_LEFT, left);

        char pct[32];
        snprintf(pct, sizeof(pct), "%d%%", (int)lround(frac * 100.0));
        cr_draw_text(&ui->r, cr, w - 90, cy, 52, 12.0, false, th->muted, ALIGN_RIGHT, pct);
        cr_draw_glyph(cr, GLYPH_CLOSE, w - 22, cy, 10.0, th->muted);
        return;
    }

    if (ui->filter_active) {
        Tab *t = cur_tab(ui);
        const char *pfx = ui->filter_recursive ? "find:" : "/";
        cr_draw_text(&ui->r, cr, 14, cy, 48, 12.5, true, th->accent, ALIGN_LEFT, pfx);
        double px = ui->filter_recursive ? 54.0 : 28.0;
        te_draw(&ui->filter_te, &ui->r, cr, px, y + 3, w - px - 120.0, FOOT_H - 6.0, 12.5, false, true);

        char cnt[48];
        snprintf(cnt, sizeof(cnt), "%zu/%zu", t->dl.vis_count, t->dl.all_count);
        cr_draw_text(&ui->r, cr, w - 110, cy, 72, 12.0, false, th->muted, ALIGN_RIGHT, cnt);
        cr_draw_glyph(cr, GLYPH_CLOSE, w - 22, cy, 10.0, th->muted);
        return;
    }

    if (ui->toast_msg[0] && mono_ms() < ui->toast_until_ms) {
        cr_draw_text(&ui->r, cr, 14, cy, w - 28, 12.0, false,
                     ui->toast_is_err ? th->danger : th->fg, ALIGN_LEFT, ui->toast_msg);
        return;
    }

    Tab *t = cur_tab(ui);
    int sel = count_selected(t);
    uint64_t bytes = 0;
    for (size_t i = 0; i < t->dl.vis_count; i++) {
        FileEntry *e = &t->dl.all[t->dl.vis[i]];
        if (e->selected && !e->is_dir) bytes += (uint64_t)e->size;
    }
    char msg[128], sz[32];
    if (bytes > 0) {
        fs_format_size((off_t)bytes, sz, sizeof(sz));
        snprintf(msg, sizeof(msg), "%d selected  \xc2\xb7  %s", sel, sz);
    } else {
        snprintf(msg, sizeof(msg), "%d selected", sel);
    }
    cr_draw_text(&ui->r, cr, 14, cy, w - 28, 12.0, false, th->muted, ALIGN_LEFT, msg);
}

static void draw_chooser_bar(AppUI *ui, cairo_t *cr) {
    if (!ui->is_chooser) return;
    Theme *th = &ui->r.theme;
    Tab *t = cur_tab(ui);
    double w = (double)ui->win_w;
    double y = (double)ui->win_h - CHOOSER_BAR_H;
    double cy = y + CHOOSER_BAR_H * 0.5;

    cr_set_color(cr, th->bg);
    cairo_rectangle(cr, 0, y, w, CHOOSER_BAR_H);
    cairo_fill(cr);
    cr_hline(cr, 0, w, y, th->border);

    const char *accept = ui->chooser.accept_label[0] ? ui->chooser.accept_label
                         : (ui->chooser.mode == CHOOSER_SAVE ? "Save"
                         : (ui->chooser.mode == CHOOSER_OPEN_DIR ? "Select Folder" : "Open"));
    double acc_w = fmax(86.0, cr_text_width(&ui->r, cr, 12.5, true, accept) + 28.0);
    double acc_x = w - 14.0 - acc_w;
    double can_w = 74.0;
    double can_x = acc_x - 8.0 - can_w;
    double by = y + (CHOOSER_BAR_H - 28.0) * 0.5;

    /* Primary accept button: crisp flat neutral fill + subtle zinc border */
    cr_fill_rounded(cr, acc_x, by, acc_w, 28.0, th->inner_radius, th->surface_hover);
    cr_stroke_rounded(cr, acc_x, by, acc_w, 28.0, th->inner_radius, 1.0, th->border_strong);
    cr_draw_text(&ui->r, cr, acc_x, cy, acc_w, 12.5, true, th->fg_bright, ALIGN_CENTER, accept);

    /* Quiet Cancel action */
    if (ui->mx >= can_x && ui->mx <= can_x + can_w && ui->my >= by && ui->my <= by + 28.0) {
        cr_fill_rounded(cr, can_x, by, can_w, 28.0, th->inner_radius, th->surface_hover);
    }
    cr_draw_text(&ui->r, cr, can_x, cy, can_w, 12.0, false, th->muted, ALIGN_CENTER, "Cancel");

    /* Optional filter trigger (quiet text + chevron per Specimen 03) */
    double left_limit = can_x - 14.0;
    if (ui->chooser.filter_count > 0 && ui->chooser.mode != CHOOSER_OPEN_DIR) {
        const char *fl = ui->chooser.filters[ui->chooser.active_filter].label;
        double fw = fmin(168.0, cr_text_width(&ui->r, cr, 12.0, false, fl) + 22.0);
        double fx = left_limit - fw;
        if (ui->overlay == OVERLAY_CHOOSER_FILTER ||
            (ui->mx >= fx && ui->mx <= fx + fw && ui->my >= by && ui->my <= by + 28.0)) {
            cr_fill_rounded(cr, fx, by, fw, 28.0, th->inner_radius, th->surface_hover);
        }
        cr_draw_text(&ui->r, cr, fx + 6, cy, fw - 20, 12.0, false, th->fg, ALIGN_LEFT, fl);
        cr_draw_glyph(cr, GLYPH_CHEVRON_DOWN, fx + fw - 9, cy, 9.0, th->muted);
        left_limit = fx - 14.0;
    }

    if (ui->chooser.mode == CHOOSER_SAVE) {
        cr_draw_text(&ui->r, cr, 14, cy, 42, 12.0, false, th->muted, ALIGN_LEFT, "Name");
        double ix = 56.0, iw = left_limit - ix;
        if (iw > 100.0) {
            cr_fill_rounded(cr, ix, by, iw, 28.0, th->inner_radius, th->surface);
            cr_stroke_rounded(cr, ix, by, iw, 28.0, th->inner_radius, 1.0,
                              ui->save_te_focused ? th->border_strong : th->border);
            te_draw(&ui->save_te, &ui->r, cr, ix, by, iw, 28.0, 12.5, false, ui->save_te_focused);
        }
    } else {
        char info[256] = {0};
        if (ui->chooser.mode == CHOOSER_OPEN_DIR) {
            snprintf(info, sizeof(info), "%.255s", t->dl.path);
        } else {
            int sc = 0;
            const char *first = NULL;
            for (size_t i = 0; i < t->dl.vis_count; i++) {
                FileEntry *e = &t->dl.all[t->dl.vis[i]];
                if (e->selected && !e->is_dir) { sc++; if (!first) first = e->name; }
            }
            if (sc == 1 && first) snprintf(info, sizeof(info), "%s", first);
            else if (sc > 1) snprintf(info, sizeof(info), "%d files selected", sc);
            else snprintf(info, sizeof(info), "Select a file");
        }
        cr_draw_text(&ui->r, cr, 14, cy, left_limit - 18.0, 12.0, false, th->muted, ALIGN_LEFT, info);
    }
}

static void draw_overlays(AppUI *ui, cairo_t *cr) {
    Theme *th = &ui->r.theme;
    Tab *t = cur_tab(ui);

    if (ui->overlay == OVERLAY_SORT) {
        HdrRightLayout hl = header_right_layout(ui, cr);
        double mw = 196.0, mh = 224.0;
        double mx = hl.sort_x1 - mw;
        if (mx < 8.0) mx = 8.0;
        double my = HEADER_H + 4.0;
        ui->ov_x = floor(mx); ui->ov_y = floor(my); ui->ov_w = mw; ui->ov_h = mh;

        cr_fill_rounded(cr, ui->ov_x, ui->ov_y, mw, mh, 8.0, th->bg);
        cr_stroke_rounded(cr, ui->ov_x, ui->ov_y, mw, mh, 8.0, 1.0, th->border);

        const char *opts[4] = { "Name", "Modified", "Size", "Type" };
        double iy = ui->ov_y + 6.0;
        for (int i = 0; i < 4; i++) {
            bool act = ((int)t->dl.sort_mode == i);
            bool hov = (ui->mx >= ui->ov_x && ui->mx <= ui->ov_x + mw && ui->my >= iy && ui->my < iy + 28);
            if (hov) cr_fill_rounded(cr, ui->ov_x + 5, iy, mw - 10, 28, th->inner_radius, th->surface_hover);
            if (act) {
                cr_set_color(cr, th->fg_bright);
                cairo_arc(cr, ui->ov_x + 16, iy + 14, 2.5, 0, 2 * M_PI);
                cairo_fill(cr);
            }
            cr_draw_text(&ui->r, cr, ui->ov_x + 28, iy + 14, mw - 40, 12.0, act,
                         act ? th->fg_bright : th->fg, ALIGN_LEFT, opts[i]);
            iy += 28.0;
        }
        cr_hline(cr, ui->ov_x + 1, ui->ov_x + mw - 1, iy + 4, th->border);
        iy += 9.0;

        const char *toggles[3] = {
            t->dl.sort_asc ? "Order: Ascending" : "Order: Descending",
            "Folders first",
            "Show hidden",
        };
        bool states[3] = { true, t->dl.dirs_first, t->dl.show_hidden };
        for (int i = 0; i < 3; i++) {
            bool hov = (ui->mx >= ui->ov_x && ui->mx <= ui->ov_x + mw && ui->my >= iy && ui->my < iy + 28);
            if (hov) cr_fill_rounded(cr, ui->ov_x + 5, iy, mw - 10, 28, th->inner_radius, th->surface_hover);
            if (i > 0 && states[i]) {
                cr_set_color(cr, th->fg_bright);
                cairo_arc(cr, ui->ov_x + 16, iy + 14, 2.5, 0, 2 * M_PI);
                cairo_fill(cr);
            }
            cr_draw_text(&ui->r, cr, ui->ov_x + 28, iy + 14, mw - 38, 12.0, false,
                         states[i] ? th->fg_bright : th->muted, ALIGN_LEFT, toggles[i]);
            iy += 28.0;
        }
        return;
    }

    if (ui->overlay == OVERLAY_CHOOSER_FILTER) {
        double mw = 216.0;
        double mh = 12.0 + (double)ui->chooser.filter_count * 28.0;
        double mx = (double)ui->win_w - 200.0 - mw;
        if (mx < 14.0) mx = 14.0;
        double my = (double)ui->win_h - CHOOSER_BAR_H - mh - 6.0;
        ui->ov_x = floor(mx); ui->ov_y = floor(my); ui->ov_w = mw; ui->ov_h = mh;

        cr_fill_rounded(cr, ui->ov_x, ui->ov_y, mw, mh, 8.0, th->bg);
        cr_stroke_rounded(cr, ui->ov_x, ui->ov_y, mw, mh, 8.0, 1.0, th->border);
        double iy = ui->ov_y + 6.0;
        for (int i = 0; i < ui->chooser.filter_count; i++) {
            bool act = (i == ui->chooser.active_filter);
            bool hov = (ui->mx >= ui->ov_x && ui->mx <= ui->ov_x + mw && ui->my >= iy && ui->my < iy + 28.0);
            if (hov) cr_fill_rounded(cr, ui->ov_x + 5, iy, mw - 10, 28, th->inner_radius, th->surface_hover);
            if (act) {
                cr_set_color(cr, th->fg_bright);
                cairo_arc(cr, ui->ov_x + 16, iy + 14, 2.5, 0, 2 * M_PI);
                cairo_fill(cr);
            }
            cr_draw_text(&ui->r, cr, ui->ov_x + 28, iy + 14, mw - 38, 12.0, act,
                         act ? th->fg_bright : th->fg, ALIGN_LEFT, ui->chooser.filters[i].label);
            iy += 28.0;
        }
        return;
    }

    if (ui->overlay == OVERLAY_CTX) {
        cr_fill_rounded(cr, ui->ov_x, ui->ov_y, ui->ov_w, ui->ov_h, 8.0, th->bg);
        cr_stroke_rounded(cr, ui->ov_x, ui->ov_y, ui->ov_w, ui->ov_h, 8.0, 1.0, th->border);

        double iy = ui->ov_y + 6.0;
        double sub_y = iy;
        for (int i = 0; i < ui->ctx_count; i++) {
            MenuItem *m = &ui->ctx_items[i];
            if (m->has_sub) sub_y = iy;
            bool hov = (i == ui->ctx_hover);
            if (hov) cr_fill_rounded(cr, ui->ov_x + 5, iy, ui->ov_w - 10, 28, th->inner_radius, th->surface_hover);
            Color lc = m->danger ? th->danger : (hov ? th->fg_bright : th->fg);
            cr_draw_text(&ui->r, cr, ui->ov_x + 14, iy + 14, ui->ov_w - 72, 12.0, false, lc, ALIGN_LEFT, m->label);
            if (m->has_sub) {
                cr_draw_glyph(cr, GLYPH_CHEVRON_RIGHT, ui->ov_x + ui->ov_w - 16, iy + 14, 9.0, th->muted);
            } else if (m->key_hint[0]) {
                cr_draw_text(&ui->r, cr, ui->ov_x + ui->ov_w - 64, iy + 14, 50, 11.0, false, th->muted, ALIGN_RIGHT, m->key_hint);
            }
            iy += 28.0;
            if (m->sep_after) {
                cr_hline(cr, ui->ov_x + 1, ui->ov_x + ui->ov_w - 1, iy + 4, th->border);
                iy += 9.0;
            }
        }

        if (ui->open_with_shown) {
            /* Submenu: matched apps (default marked with quiet right pin) + hairline + Other Application... */
            double sw = 216.0;
            double sh = 12.0 + (double)ui->open_with_count * 28.0 + (ui->open_with_count > 0 ? 9.0 : 0.0) + 28.0;
            double sx = ui->ov_x + ui->ov_w + 4.0;
            if (sx + sw > (double)ui->win_w - 8.0) sx = ui->ov_x - sw - 4.0;
            double sy = sub_y - 6.0;
            if (sy + sh > (double)ui->win_h - 8.0) sy = (double)ui->win_h - sh - 8.0;
            if (sy < 8.0) sy = 8.0;

            cr_fill_rounded(cr, sx, sy, sw, sh, 8.0, th->bg);
            cr_stroke_rounded(cr, sx, sy, sw, sh, 8.0, 1.0, th->border);
            double ay = sy + 6.0;
            for (int i = 0; i < ui->open_with_count; i++) {
                bool ah = (i == ui->open_with_hover);
                if (ah) cr_fill_rounded(cr, sx + 5, ay, sw - 10, 28, th->inner_radius, th->surface_hover);
                cr_draw_text(&ui->r, cr, sx + 14, ay + 14, sw - 44, 12.0, i == 0,
                             (i == 0 || ah) ? th->fg_bright : th->fg, ALIGN_LEFT, ui->open_with_apps[i].name);
                /* Quiet saved default pin (Specimen 02: right-click any row moves pin!) */
                if (i == 0) cr_draw_glyph(cr, GLYPH_PIN, sx + sw - 18, ay + 14, 11.0, th->muted);
                ay += 28.0;
            }
            if (ui->open_with_count > 0) {
                cr_hline(cr, sx + 1, sx + sw - 1, ay + 4, th->border);
                ay += 9.0;
            }
            bool oh = (ui->open_with_hover == ui->open_with_count);
            if (oh) cr_fill_rounded(cr, sx + 5, ay, sw - 10, 28, th->inner_radius, th->surface_hover);
            cr_draw_text(&ui->r, cr, sx + 14, ay + 14, sw - 28, 12.0, false,
                         oh ? th->fg_bright : th->muted, ALIGN_LEFT, "Other Application...");
        }
        return;
    }

    if (ui->overlay == OVERLAY_PROPS) {
        double mw = 448.0;
        double step = 26.0;
        bool has_disk_row = (!ui->props.is_archive_entry &&
                             (ui->props.disk_bytes > 0 || ui->props.scanning || ui->props.is_dir || ui->props.is_multi));
        bool has_openwith = (!ui->props.is_multi && !ui->props.is_dir);
        bool has_target = (!ui->props.is_multi && ui->props.is_symlink && !ui->props.is_archive_entry);
        bool has_times = !ui->props.is_multi;
        bool has_vol = ui->props.vol.valid;

        double mh = 42.0 + 14.0; /* header + top pad */
        if (ui->props.is_multi) {
            mh += 3.0 * step + (has_disk_row ? step : 0.0);
        } else {
            int sec1 = 4 /* Path, Type, Size, Permissions */
                       + (has_openwith ? 1 : 0)
                       + (has_disk_row ? 1 : 0)
                       + (has_target ? 1 : 0);
            mh += (double)sec1 * step;
        }
        if (has_times) {
            int nt = ui->props.is_archive_entry ? 1 : 3; /* Created, Modified, Accessed */
            mh += 8.0 + (double)nt * step;
        }
        if (has_vol) {
            mh += 8.0 + step + 22.0; /* hairline + Filesystem row + Free space bar & caption */
        }
        mh += 16.0; /* bottom pad matching top header-to-row rhythm */

        double mx = floor(((double)ui->win_w - mw) * 0.5);
        double my = floor(((double)ui->win_h - mh) * 0.5);
        ui->ov_x = mx; ui->ov_y = my; ui->ov_w = mw; ui->ov_h = mh;
        ui->props.openwith_y = 0.0;
        ui->props.target_y = 0.0;

        cr_fill_rounded(cr, mx, my, mw, mh, 10.0, th->bg);
        cr_stroke_rounded(cr, mx, my, mw, mh, 10.0, 1.0, th->border);
        cr_draw_text(&ui->r, cr, mx + 18, my + 22, mw - 56, 13.5, true, th->fg_bright, ALIGN_LEFT, ui->props.name);
        bool chov = (ui->mx >= mx + mw - 36 && ui->mx <= mx + mw - 8 && ui->my >= my + 8 && ui->my <= my + 36);
        if (chov) cr_fill_rounded(cr, mx + mw - 34, my + 10, 24, 24, th->inner_radius, th->surface_hover);
        cr_draw_glyph(cr, GLYPH_CLOSE, mx + mw - 22, my + 22, 10.0, chov ? th->fg_bright : th->muted);
        cr_hline(cr, mx + 1, mx + mw - 1, my + 42, th->border);

        char sz[64], dsz[64], dsz_disp[72];
        fs_format_size((off_t)ui->props.bytes, sz, sizeof(sz));
        fs_format_size((off_t)ui->props.disk_bytes, dsz, sizeof(dsz));
        bool has_scan_prog = (ui->props.bytes > 0 || ui->props.sub_files > 0 || ui->props.sub_dirs > 0);
        if (ui->props.scanning && ui->props.disk_bytes == 0) {
            snprintf(dsz_disp, sizeof(dsz_disp), "Calculating\xe2\x80\xa6");
        } else if (ui->props.scanning) {
            snprintf(dsz_disp, sizeof(dsz_disp), "%s\xe2\x80\xa6", dsz);
        } else {
            snprintf(dsz_disp, sizeof(dsz_disp), "%s", dsz);
        }
        Color dsz_col = (ui->props.scanning && ui->props.disk_bytes == 0) ? th->muted : th->fg;
        double ry = my + 62.0;

        if (ui->props.is_multi) {
            char breakdown[128], tot_disp[72];
            snprintf(breakdown, sizeof(breakdown), "%d files, %d folders", ui->props.multi_files, ui->props.multi_dirs);
            if (ui->props.scanning && !has_scan_prog) snprintf(tot_disp, sizeof(tot_disp), "Calculating\xe2\x80\xa6");
            else if (ui->props.scanning) snprintf(tot_disp, sizeof(tot_disp), "%s\xe2\x80\xa6", sz);
            else snprintf(tot_disp, sizeof(tot_disp), "%s", sz);
            cr_draw_text(&ui->r, cr, mx + 18, ry, 98, 12.0, false, th->muted, ALIGN_LEFT, "Contains");
            cr_draw_text(&ui->r, cr, mx + 120, ry, mw - 138, 12.0, false, th->fg, ALIGN_LEFT, breakdown);
            ry += step;
            cr_draw_text(&ui->r, cr, mx + 18, ry, 98, 12.0, false, th->muted, ALIGN_LEFT, "Total size");
            cr_draw_text(&ui->r, cr, mx + 120, ry, mw - 138, 12.0, false,
                         (ui->props.scanning && !has_scan_prog) ? th->muted : th->fg_bright, ALIGN_LEFT, tot_disp);
            ry += step;
            if (has_disk_row) {
                cr_draw_text(&ui->r, cr, mx + 18, ry, 98, 12.0, false, th->muted, ALIGN_LEFT, "On disk");
                cr_draw_text(&ui->r, cr, mx + 120, ry, mw - 138, 12.0, false, dsz_col, ALIGN_LEFT, dsz_disp);
                ry += step;
            }
            cr_draw_text(&ui->r, cr, mx + 18, ry, 98, 12.0, false, th->muted, ALIGN_LEFT, "Location");
            cr_draw_text(&ui->r, cr, mx + 120, ry, mw - 138, 12.0, false, th->fg, ALIGN_LEFT, ui->props.full_path);
            ry += step;
        } else {
            char size_row[128];
            Color sz_col = th->fg;
            if (ui->props.is_dir && !ui->props.is_archive_entry) {
                if (ui->props.scanning && !has_scan_prog) {
                    snprintf(size_row, sizeof(size_row), "Calculating\xe2\x80\xa6");
                    sz_col = th->muted;
                } else if (ui->props.scanning) {
                    snprintf(size_row, sizeof(size_row), "%s (%d files, %d folders)\xe2\x80\xa6",
                             sz, ui->props.sub_files, ui->props.sub_dirs);
                } else {
                    snprintf(size_row, sizeof(size_row), "%s (%d files, %d folders)",
                             sz, ui->props.sub_files, ui->props.sub_dirs);
                }
            } else if (ui->props.is_dir) {
                snprintf(size_row, sizeof(size_row), "\xe2\x80\x94");
            } else {
                snprintf(size_row, sizeof(size_row), "%s", sz);
            }

            cr_draw_text(&ui->r, cr, mx + 18, ry, 98, 12.0, false, th->muted, ALIGN_LEFT, "Path");
            cr_draw_text(&ui->r, cr, mx + 120, ry, mw - 138, 12.0, false, th->fg, ALIGN_LEFT, ui->props.full_path);
            ry += step;

            cr_draw_text(&ui->r, cr, mx + 18, ry, 98, 12.0, false, th->muted, ALIGN_LEFT, "Type");
            cr_draw_text(&ui->r, cr, mx + 120, ry, mw - 138, 12.0, false, th->fg, ALIGN_LEFT, ui->props.mime);
            ry += step;

            if (has_openwith) {
                ui->props.openwith_y = ry;
                cr_draw_text(&ui->r, cr, mx + 18, ry, 98, 12.0, false, th->muted, ALIGN_LEFT, "Opens with");
                double tw = cr_text_width(&ui->r, cr, 12.0, false, ui->props.default_app);
                double trig_w = fmin(mw - 138, tw + 26.0);
                bool hov = (ui->mx >= mx + 114 && ui->mx <= mx + 114 + trig_w && ui->my >= ry - 12 && ui->my <= ry + 12);
                if (hov) cr_fill_rounded(cr, mx + 114, ry - 12, trig_w, 24, th->inner_radius, th->surface_hover);
                cr_draw_text(&ui->r, cr, mx + 120, ry, trig_w - 22, 12.0, false,
                             hov ? th->fg_bright : th->fg, ALIGN_LEFT, ui->props.default_app);
                cr_draw_glyph(cr, GLYPH_CHEVRON_DOWN, mx + 114 + trig_w - 9, ry, 9.0, th->muted);
                ry += step;
            }

            cr_draw_text(&ui->r, cr, mx + 18, ry, 98, 12.0, false, th->muted, ALIGN_LEFT, "Size");
            cr_draw_text(&ui->r, cr, mx + 120, ry, mw - 138, 12.0, false, sz_col, ALIGN_LEFT, size_row);
            ry += step;

            if (has_disk_row) {
                cr_draw_text(&ui->r, cr, mx + 18, ry, 98, 12.0, false, th->muted, ALIGN_LEFT, "On disk");
                cr_draw_text(&ui->r, cr, mx + 120, ry, mw - 138, 12.0, false, dsz_col, ALIGN_LEFT, dsz_disp);
                ry += step;
            }

            cr_draw_text(&ui->r, cr, mx + 18, ry, 98, 12.0, false, th->muted, ALIGN_LEFT, "Permissions");
            cr_draw_text(&ui->r, cr, mx + 120, ry, mw - 138, 12.0, false, th->fg, ALIGN_LEFT, ui->props.perms);
            ry += step;

            if (has_target) {
                ui->props.target_y = ry;
                cr_draw_text(&ui->r, cr, mx + 18, ry, 98, 12.0, false, th->muted, ALIGN_LEFT, "Target");
                bool thov = (ui->mx >= mx + 114 && ui->mx <= mx + mw - 18 && ui->my >= ry - 12 && ui->my <= ry + 12);
                if (thov) cr_fill_rounded(cr, mx + 114, ry - 12, mw - 132, 24, th->inner_radius, th->surface_hover);
                cr_draw_text(&ui->r, cr, mx + 120, ry, mw - 144, 12.0, false,
                             thov ? th->fg_bright : th->fg, ALIGN_LEFT, ui->props.link_target);
                ry += step;
            }

            /* Timestamps section */
            cr_hline(cr, mx + 1, mx + mw - 1, ry - 6.0, th->border);
            ry += 8.0;
            if (!ui->props.is_archive_entry) {
                cr_draw_text(&ui->r, cr, mx + 18, ry, 98, 12.0, false, th->muted, ALIGN_LEFT, "Created");
                cr_draw_text(&ui->r, cr, mx + 120, ry, mw - 138, 12.0, false, th->fg, ALIGN_LEFT, ui->props.created_str);
                ry += step;
            }
            cr_draw_text(&ui->r, cr, mx + 18, ry, 98, 12.0, false, th->muted, ALIGN_LEFT, "Modified");
            cr_draw_text(&ui->r, cr, mx + 120, ry, mw - 138, 12.0, false, th->fg, ALIGN_LEFT, ui->props.mod_str);
            ry += step;
            if (!ui->props.is_archive_entry) {
                cr_draw_text(&ui->r, cr, mx + 18, ry, 98, 12.0, false, th->muted, ALIGN_LEFT, "Accessed");
                cr_draw_text(&ui->r, cr, mx + 120, ry, mw - 138, 12.0, false, th->fg, ALIGN_LEFT, ui->props.accessed_str);
                ry += step;
            }
        }

        if (has_vol) {
            cr_hline(cr, mx + 1, mx + mw - 1, ry - 6.0, th->border);
            ry += 8.0;

            char vol_line[320];
            if (ui->props.vol.fstype[0] && ui->props.vol.device[0]) {
                snprintf(vol_line, sizeof(vol_line), "%.31s  \xc2\xb7  %.100s  \xc2\xb7  %.140s",
                         ui->props.vol.fstype, ui->props.vol.mount_point, ui->props.vol.device);
            } else {
                snprintf(vol_line, sizeof(vol_line), "%.255s", ui->props.vol.mount_point);
            }
            cr_draw_text(&ui->r, cr, mx + 18, ry, 98, 12.0, false, th->muted, ALIGN_LEFT, "Filesystem");
            cr_draw_text(&ui->r, cr, mx + 120, ry, mw - 138, 12.0, false, th->fg, ALIGN_LEFT, vol_line);
            ry += step;

            cr_draw_text(&ui->r, cr, mx + 18, ry + 5.0, 98, 12.0, false, th->muted, ALIGN_LEFT, "Free space");
            double bx = mx + 120.0, bw = mw - 138.0, by = ry - 2.0;
            cr_fill_rounded(cr, bx, by, bw, 4.0, 2.0, th->border);
            double fw = floor(bw * ui->props.vol.used_frac);
            if (fw < 4.0 && ui->props.vol.used_frac > 0.0) fw = 4.0;
            if (fw > bw) fw = bw;
            Color bar_c = ui->props.vol.used_frac >= 0.95 ? th->danger
                        : (ui->props.vol.used_frac >= 0.85 ? th->warn : th->fg);
            if (fw > 0.0) cr_fill_rounded(cr, bx, by, fw, 4.0, 2.0, bar_c);

            char f_str[32], t_str[32], cap[128];
            fs_format_size((off_t)ui->props.vol.free_bytes, f_str, sizeof(f_str));
            fs_format_size((off_t)ui->props.vol.total_bytes, t_str, sizeof(t_str));
            int pct = (int)lround(ui->props.vol.used_frac * 100.0);
            snprintf(cap, sizeof(cap), "%s free of %s (%d%% used)", f_str, t_str, pct);
            cr_draw_text(&ui->r, cr, bx, ry + 14.0, bw, 11.5, false, th->muted, ALIGN_LEFT, cap);
        }
        return;
    }

    if (ui->overlay == OVERLAY_SETTINGS) {
        /* Single-plane opaque Settings overlay (DESIGN.md / popover_display.png / 01_tabs.png) */
        double mw = 444.0, mh = 408.0;
        double mx = floor(((double)ui->win_w - mw) * 0.5);
        double my = floor(((double)ui->win_h - mh) * 0.5);
        ui->ov_x = mx; ui->ov_y = my; ui->ov_w = mw; ui->ov_h = mh;

        cr_fill_rounded(cr, mx, my, mw, mh, 10.0, th->bg);
        cr_stroke_rounded(cr, mx, my, mw, mh, 10.0, 1.0, th->border);
        cr_draw_text(&ui->r, cr, mx + 18, my + 22, mw - 56, 13.5, true, th->fg_bright, ALIGN_LEFT, "Settings");
        bool chov = (ui->mx >= mx + mw - 36 && ui->mx <= mx + mw - 8 && ui->my >= my + 8 && ui->my <= my + 36);
        if (chov) cr_fill_rounded(cr, mx + mw - 34, my + 10, 24, 24, th->inner_radius, th->surface_hover);
        cr_draw_glyph(cr, GLYPH_CLOSE, mx + mw - 22, my + 22, 10.0, chov ? th->fg_bright : th->muted);
        cr_hline(cr, mx + 1, mx + mw - 1, my + 42, th->border);

        double right_x = mx + mw - 18.0;
        double ry = my + 66.0;

        /* Helper inline macro-style drawing for right-aligned flat option segments */
        #define DRAW_SEG_ROW(ROW_I, LBL, OPTS, NOPTS, ACTIVE_IDX) do { \
            cr_draw_text(&ui->r, cr, mx + 18, ry, 148, 12.0, false, th->muted, ALIGN_LEFT, LBL); \
            double sx = right_x; \
            for (int k = (NOPTS) - 1; k >= 0; k--) { \
                double tw = cr_text_width(&ui->r, cr, 12.0, k == (ACTIVE_IDX), (OPTS)[k]); \
                double sw = tw + 16.0; \
                sx -= sw; \
                ui->set_seg_x0[(ROW_I)][k] = sx; \
                ui->set_seg_x1[(ROW_I)][k] = sx + sw; \
                bool act = (k == (ACTIVE_IDX)); \
                bool hov = (ui->mx >= sx && ui->mx <= sx + sw && ui->my >= ry - 12 && ui->my <= ry + 12); \
                if (act || hov) cr_fill_rounded(cr, sx, ry - 12, sw, 24, th->inner_radius, act ? th->surface_hover : th->surface); \
                cr_draw_text(&ui->r, cr, sx, ry, sw, 12.0, act, act ? th->fg_bright : (hov ? th->fg : th->muted), ALIGN_CENTER, (OPTS)[k]); \
                sx -= 4.0; \
            } \
            ry += 32.0; \
        } while (0)

        const char *o_start[2] = { "Last folder", "Home" };
        DRAW_SEG_ROW(0, "Startup", o_start, 2, ui->pref_startup_last ? 0 : 1);

        const char *o_view[2] = { "Grid", "List" };
        DRAW_SEG_ROW(1, "Default view", o_view, 2, ui->list_mode ? 1 : 0);

        const char *o_gsz[5] = { "64", "80", "96", "112", "128" };
        int gsz_idx = (ui->grid_icon_sz - 64) / 16;
        if (gsz_idx < 0) gsz_idx = 0;
        if (gsz_idx > 4) gsz_idx = 4;
        DRAW_SEG_ROW(2, "Grid size", o_gsz, 5, gsz_idx);

        const char *o_lsz[4] = { "18", "24", "32", "40" };
        int lsz_idx = (ui->list_icon_sz == 40) ? 3 : (ui->list_icon_sz == 32 ? 2 : (ui->list_icon_sz == 24 ? 1 : 0));
        DRAW_SEG_ROW(3, "List size", o_lsz, 4, lsz_idx);

        const char *o_clk[2] = { "Double-click", "Single-click" };
        DRAW_SEG_ROW(4, "Open items", o_clk, 2, ui->pref_single_click ? 1 : 0);

        const char *o_arc[2] = { "Archive window", "Extract" };
        DRAW_SEG_ROW(5, "Open archives", o_arc, 2, ui->pref_arc_browse ? 0 : 1);
        #undef DRAW_SEG_ROW

        cr_hline(cr, mx + 1, mx + mw - 1, ry - 10.0, th->border);
        ry += 8.0;

        /* Toggle rows matching popover_display.png */
        const char *t_lbl[3] = { "Folders first", "Show hidden files", "Confirm permanent delete" };
        bool t_val[3] = { t->dl.dirs_first, t->dl.show_hidden, ui->pref_confirm_delete };
        for (int i = 0; i < 3; i++) {
            cr_draw_text(&ui->r, cr, mx + 18, ry, 240, 12.0, false, th->muted, ALIGN_LEFT, t_lbl[i]);
            double sw = 34.0, sh = 18.0;
            double sx = right_x - sw, sy = ry - 9.0;
            cr_fill_rounded(cr, sx, sy, sw, sh, 9.0, t_val[i] ? th->accent : th->surface_hover);
            cr_set_color(cr, t_val[i] ? th->accent_fg : th->muted);
            cairo_arc(cr, t_val[i] ? (sx + sw - 9.0) : (sx + 9.0), ry, 6.0, 0, 2 * M_PI);
            cairo_fill(cr);
            ry += 32.0;
        }

        cr_hline(cr, mx + 1, mx + mw - 1, ry - 10.0, th->border);
        ry += 10.0;

        /* Thumbnail cache stats + Clear button */
        cr_draw_text(&ui->r, cr, mx + 18, ry, 148, 12.0, false, th->muted, ALIGN_LEFT, "Thumbnail cache");
        char csz[32], cinfo[64];
        fs_format_size((off_t)ui->cache_bytes, csz, sizeof(csz));
        snprintf(cinfo, sizeof(cinfo), "%s (%d)", csz, ui->cache_files);
        double clr_w = 54.0;
        double clr_x = right_x - clr_w;
        bool clr_hov = (ui->mx >= clr_x && ui->mx <= right_x && ui->my >= ry - 12 && ui->my <= ry + 12);
        if (clr_hov) cr_fill_rounded(cr, clr_x, ry - 12, clr_w, 24, th->inner_radius, th->surface_hover);
        cr_draw_text(&ui->r, cr, clr_x, ry, clr_w, 12.0, false, clr_hov ? th->fg_bright : th->fg, ALIGN_CENTER, "Clear");
        cr_draw_text(&ui->r, cr, mx + 166, ry, clr_x - (mx + 174), 12.0, false, th->muted, ALIGN_RIGHT, cinfo);
        return;
    }

    if (ui->overlay == OVERLAY_APP_CHOOSER) {
        double mw = 400.0, mh = 436.0;
        double mx = floor(((double)ui->win_w - mw) * 0.5);
        double my = floor(((double)ui->win_h - mh) * 0.5);
        ui->ov_x = mx; ui->ov_y = my; ui->ov_w = mw; ui->ov_h = mh;

        cr_fill_rounded(cr, mx, my, mw, mh, 10.0, th->bg);
        cr_stroke_rounded(cr, mx, my, mw, mh, 10.0, 1.0, th->border);

        cr_draw_text(&ui->r, cr, mx + 16, my + 22, mw - 140, 13.0, true, th->fg_bright, ALIGN_LEFT, "Choose Application");
        cr_draw_text(&ui->r, cr, mx + mw - 166, my + 22, 132, 11.0, false, th->muted, ALIGN_RIGHT, ui->app_target_mime);
        cr_draw_glyph(cr, GLYPH_CLOSE, mx + mw - 20, my + 22, 10.0, th->muted);
        cr_hline(cr, mx + 1, mx + mw - 1, my + 42, th->border);

        /* Search input */
        cr_fill_rounded(cr, mx + 14, my + 52, mw - 28, 30, th->inner_radius, th->surface);
        cr_stroke_rounded(cr, mx + 14, my + 52, mw - 28, 30, th->inner_radius, 1.0, th->border_strong);
        if (!ui->app_search_te.buf[0]) {
            cr_draw_text(&ui->r, cr, mx + 26, my + 67, mw - 48, 12.0, false, th->muted, ALIGN_LEFT, "Filter applications...");
        }
        te_draw(&ui->app_search_te, &ui->r, cr, mx + 14, my + 52, mw - 28, 30, 12.5, false, true);

        /* Scrollable application list */
        double list_y = my + 90.0, list_h = mh - 168.0;
        cairo_save(cr);
        cairo_rectangle(cr, mx + 1, list_y, mw - 2, list_h);
        cairo_clip(cr);

        double ry = list_y + 4.0 - ui->app_scroll_y;
        int idx = 0;
        if (ui->app_rec_count > 0) {
            cr_draw_text(&ui->r, cr, mx + 16, ry + 10, mw - 32, 11.0, false, th->muted, ALIGN_LEFT, "Recommended");
            ry += 22.0;
            for (int i = 0; i < ui->app_rec_count; i++, idx++) {
                bool sel = (idx == ui->app_sel_idx);
                bool hov = (idx == ui->app_hover_idx);
                bool is_def = (strcmp(ui->app_rec[i].desktop_id, ui->app_default_id) == 0);
                if (sel || hov) cr_fill_rounded(cr, mx + 10, ry, mw - 20, 28, th->inner_radius, sel ? th->surface_hover : th->surface);
                cr_draw_text(&ui->r, cr, mx + 18, ry + 14, mw - 56, 12.5, sel || is_def,
                             (sel || is_def) ? th->fg_bright : th->fg, ALIGN_LEFT, ui->app_rec[i].name);
                if (is_def) cr_draw_glyph(cr, GLYPH_PIN, mx + mw - 24, ry + 14, 11.0, th->muted);
                ry += 30.0;
            }
            cr_hline(cr, mx + 1, mx + mw - 1, ry + 4, th->border);
            ry += 12.0;
            cr_draw_text(&ui->r, cr, mx + 16, ry + 10, mw - 32, 11.0, false, th->muted, ALIGN_LEFT, "All Applications");
            ry += 22.0;
        }
        for (int i = 0; i < ui->app_all_count; i++, idx++) {
            if (ry + 30.0 >= list_y && ry <= list_y + list_h) {
                bool sel = (idx == ui->app_sel_idx);
                bool hov = (idx == ui->app_hover_idx);
                bool is_def = (strcmp(ui->app_all[i].desktop_id, ui->app_default_id) == 0);
                if (sel || hov) cr_fill_rounded(cr, mx + 10, ry, mw - 20, 28, th->inner_radius, sel ? th->surface_hover : th->surface);
                cr_draw_text(&ui->r, cr, mx + 18, ry + 14, mw - 56, 12.5, sel || is_def,
                             (sel || is_def) ? th->fg_bright : th->fg, ALIGN_LEFT, ui->app_all[i].name);
                if (is_def) cr_draw_glyph(cr, GLYPH_PIN, mx + mw - 24, ry + 14, 11.0, th->muted);
            }
            ry += 30.0;
        }
        cairo_restore(cr);

        /* Footer: Set as default toggle + Cancel / Apply */
        double fy = my + mh - 74.0;
        cr_hline(cr, mx + 1, mx + mw - 1, fy, th->border);
        cr_stroke_rounded(cr, mx + 16, fy + 12, 14, 14, 3.0, 1.0, ui->app_set_default ? th->accent : th->border);
        if (ui->app_set_default) cr_fill_rounded(cr, mx + 19, fy + 15, 8, 8, 1.5, th->accent);
        cr_draw_text(&ui->r, cr, mx + 38, fy + 19, mw - 54, 12.0, false, th->fg, ALIGN_LEFT, "Set as default for this file type");

        cr_fill_rounded(cr, mx + mw - 98, fy + 38, 82, 26, th->inner_radius, th->surface_hover);
        cr_stroke_rounded(cr, mx + mw - 98, fy + 38, 82, 26, th->inner_radius, 1.0, th->border_strong);
        cr_draw_text(&ui->r, cr, mx + mw - 98, fy + 51, 82, 12.0, true, th->fg_bright, ALIGN_CENTER,
                     ui->app_launch_after ? "Open" : "Apply");
        cr_draw_text(&ui->r, cr, mx + mw - 180, fy + 51, 74, 12.0, false, th->muted, ALIGN_CENTER, "Cancel");
        return;
    }

    if (ui->overlay == OVERLAY_NEW_FOLDER || ui->overlay == OVERLAY_NEW_FILE ||
        ui->overlay == OVERLAY_LUKS_PASS || ui->overlay == OVERLAY_ARC_PASS) {
        double mw = 360.0, mh = 132.0;
        double mx = floor(((double)ui->win_w - mw) * 0.5);
        double my = floor(((double)ui->win_h - mh) * 0.5);
        ui->ov_x = mx; ui->ov_y = my; ui->ov_w = mw; ui->ov_h = mh;

        cr_fill_rounded(cr, mx, my, mw, mh, 10.0, th->bg);
        cr_stroke_rounded(cr, mx, my, mw, mh, 10.0, 1.0, th->border);
        const char *title = (ui->overlay == OVERLAY_NEW_FOLDER) ? "New Folder"
                            : (ui->overlay == OVERLAY_NEW_FILE ? "New File"
                            : (ui->overlay == OVERLAY_ARC_PASS ? "Unlock Encrypted Archive" : "Unlock Encrypted Volume"));
        cr_draw_text(&ui->r, cr, mx + 18, my + 22, mw - 36, 13.0, true, th->fg_bright, ALIGN_LEFT, title);
        cr_hline(cr, mx + 1, mx + mw - 1, my + 42, th->border);

        bool is_pass = (ui->overlay == OVERLAY_LUKS_PASS || ui->overlay == OVERLAY_ARC_PASS);
        cr_fill_rounded(cr, mx + 18, my + 56, mw - 36, 30, th->inner_radius, th->surface);
        cr_stroke_rounded(cr, mx + 18, my + 56, mw - 36, 30, th->inner_radius, 1.0, th->border_strong);
        te_draw(&ui->modal_te, &ui->r, cr, mx + 18, my + 56, mw - 36, 30, 12.5, is_pass, true);

        cr_fill_rounded(cr, mx + mw - 98, my + 96, 80, 26, th->inner_radius, th->surface_hover);
        cr_draw_text(&ui->r, cr, mx + mw - 98, my + 109, 80, 12.0, true, th->fg_bright, ALIGN_CENTER,
                     is_pass ? "Unlock" : "Create");
        cr_draw_text(&ui->r, cr, mx + mw - 180, my + 109, 74, 12.0, false, th->muted, ALIGN_CENTER, "Cancel");
        return;
    }

    if (ui->overlay == OVERLAY_CONFIRM_DELETE || ui->overlay == OVERLAY_CONFIRM_EMPTY_TRASH ||
        ui->overlay == OVERLAY_CONFIRM_CLOSE || ui->overlay == OVERLAY_CONFIRM_OVERWRITE) {
        double mw = 380.0, mh = 114.0;
        double mx = floor(((double)ui->win_w - mw) * 0.5);
        double my = floor(((double)ui->win_h - mh) * 0.5);
        ui->ov_x = mx; ui->ov_y = my; ui->ov_w = mw; ui->ov_h = mh;

        cr_fill_rounded(cr, mx, my, mw, mh, 10.0, th->bg);
        cr_stroke_rounded(cr, mx, my, mw, mh, 10.0, 1.0, th->border);
        char title[160], sub[128], act[32];
        if (ui->overlay == OVERLAY_CONFIRM_EMPTY_TRASH) {
            snprintf(title, sizeof(title), "Empty Trash permanently?");
            snprintf(sub, sizeof(sub), "This cannot be undone.");
            snprintf(act, sizeof(act), "Empty");
        } else if (ui->overlay == OVERLAY_CONFIRM_CLOSE) {
            snprintf(title, sizeof(title), "File transfer in progress");
            snprintf(sub, sizeof(sub), "Closing now will cancel the active transfer.");
            snprintf(act, sizeof(act), "Cancel & Quit");
        } else if (ui->overlay == OVERLAY_CONFIRM_OVERWRITE) {
            const char *b = strrchr(ui->pending_save_path, '/');
            snprintf(title, sizeof(title), "Replace %.80s?", b ? b + 1 : ui->pending_save_path);
            snprintf(sub, sizeof(sub), "A file with this name already exists.");
            snprintf(act, sizeof(act), "Replace");
        } else if (t->arc) {
            int n = count_selected(t);
            if (n < 1) n = 1;
            snprintf(title, sizeof(title), "Remove %d item%s from archive?", n, n == 1 ? "" : "s");
            snprintf(sub, sizeof(sub), "The archive will be updated immediately.");
            snprintf(act, sizeof(act), "Remove");
        } else {
            int n = count_selected(t);
            if (n < 1) n = 1;
            snprintf(title, sizeof(title), "Delete %d item%s permanently?", n, n == 1 ? "" : "s");
            snprintf(sub, sizeof(sub), "This cannot be undone.");
            snprintf(act, sizeof(act), "Delete");
        }
        cr_draw_text(&ui->r, cr, mx + 18, my + 28, mw - 36, 13.0, true, th->fg_bright, ALIGN_LEFT, title);
        cr_draw_text(&ui->r, cr, mx + 18, my + 52, mw - 36, 12.0, false, th->muted, ALIGN_LEFT, sub);

        double bw = fmax(84.0, cr_text_width(&ui->r, cr, 12.0, true, act) + 24.0);
        cr_fill_rounded(cr, mx + mw - 18 - bw, my + 74, bw, 28, th->inner_radius, (Color){ 0.28, 0.11, 0.13, 1.0 });
        cr_stroke_rounded(cr, mx + mw - 18 - bw, my + 74, bw, 28, th->inner_radius, 1.0, th->danger);
        cr_draw_text(&ui->r, cr, mx + mw - 18 - bw, my + 88, bw, 12.0, true, th->danger, ALIGN_CENTER, act);
        cr_draw_text(&ui->r, cr, mx + mw - 18 - bw - 82, my + 88, 74, 12.0, false, th->muted, ALIGN_CENTER, "Cancel");
        return;
    }

    if (ui->overlay == OVERLAY_CONFLICT) {
        double mw = 410.0, mh = 152.0;
        double mx = floor(((double)ui->win_w - mw) * 0.5);
        double my = floor(((double)ui->win_h - mh) * 0.5);
        ui->ov_x = mx; ui->ov_y = my; ui->ov_w = mw; ui->ov_h = mh;

        cr_fill_rounded(cr, mx, my, mw, mh, 10.0, th->bg);
        cr_stroke_rounded(cr, mx, my, mw, mh, 10.0, 1.0, th->border);
        cr_draw_text(&ui->r, cr, mx + 18, my + 24, mw - 36, 13.0, true, th->fg_bright, ALIGN_LEFT, "File already exists");
        const char *base = strrchr(ui->op_prog.conflict_dst, '/');
        cr_draw_text(&ui->r, cr, mx + 18, my + 48, mw - 36, 12.0, false, th->fg, ALIGN_LEFT,
                     base ? base + 1 : ui->op_prog.conflict_dst);

        cr_stroke_rounded(cr, mx + 18, my + 70, 14, 14, 3.0, 1.0, ui->conflict_apply_all ? th->accent : th->border);
        if (ui->conflict_apply_all) cr_fill_rounded(cr, mx + 21, my + 73, 8, 8, 1.5, th->accent);
        cr_draw_text(&ui->r, cr, mx + 40, my + 77, 160, 12.0, false, th->muted, ALIGN_LEFT, "Apply to all");

        const char *btns[3] = { "Overwrite", "Rename", "Skip" };
        for (int i = 0; i < 3; i++) {
            double bx = mx + 18 + i * 96.0;
            cr_fill_rounded(cr, bx, my + 106, 86, 28, th->inner_radius, th->surface_hover);
            cr_draw_text(&ui->r, cr, bx, my + 120, 86, 12.0, i == 0, th->fg_bright, ALIGN_CENTER, btns[i]);
        }
        cr_draw_text(&ui->r, cr, mx + mw - 76, my + 120, 60, 12.0, false, th->muted, ALIGN_CENTER, "Cancel");
    }
}

static void render_frame(AppUI *ui, cairo_t *cr, int lw, int lh, double scale) {
    ui->win_w = lw;
    ui->win_h = lh;
    ui->scale = scale;

    cr_set_color(cr, ui->r.theme.bg);
    cairo_paint(cr);

    draw_header(ui, cr);
    draw_tabbar(ui, cr);
    draw_sidebar(ui, cr);
    draw_archive_bar(ui, cr);
    draw_viewport(ui, cr);
    draw_status_bar(ui, cr);
    draw_chooser_bar(ui, cr);
    draw_overlays(ui, cr);
}

/* ---------- Input Handlers ---------- */

static void on_draw(WlWin *w, cairo_t *cr, int lw, int lh, double scale, void *ud) {
    (void)w;
    render_frame((AppUI *)ud, cr, lw, lh, scale);
}

static bool on_frame(WlWin *w, double dt_sec, void *ud) {
    (void)w;
    AppUI *ui = ud;
    Tab *t = cur_tab(ui);
    double diff = t->target_scroll_y - t->scroll_y;
    bool more = false;
    if (fabs(diff) > 0.35) {
        double alpha = 1.0 - exp(-dt_sec * 18.0);
        if (alpha < 0.08) alpha = 0.08;
        if (alpha > 0.75) alpha = 0.75;
        t->scroll_y += diff * alpha;
        more = true;
    } else if (diff != 0.0) {
        t->scroll_y = t->target_scroll_y;
    } else {
        return false;
    }
    if (ui->overlay == OVERLAY_NONE && ui->mx >= vp_x(ui) && ui->my >= vp_y(ui) && ui->my < body_bot_y(ui)) {
        ui->hover_item = hit_test_item(ui, t, ui->mx, ui->my);
    }
    return more;
}

static void on_resize(WlWin *w, int lw, int lh, double scale, void *ud) {
    (void)w;
    AppUI *ui = ud;
    ui->win_w = lw;
    ui->win_h = lh;
    ui->scale = scale;
    clamp_scroll(ui, cur_tab(ui));
    clamp_sidebar_scroll(ui);
}

static void update_marquee_selection(AppUI *ui) {
    Tab *t = cur_tab(ui);
    if (ui->is_chooser && ui->chooser.mode == CHOOSER_OPEN) return;
    double x1 = fmin(ui->down_x, ui->mx), y1 = fmin(ui->down_y, ui->my);
    double x2 = fmax(ui->down_x, ui->mx), y2 = fmax(ui->down_y, ui->my);
    for (size_t i = 0; i < t->dl.vis_count; i++) {
        double rx, ry, rw, rh;
        item_rect(ui, t, (int)i, &rx, &ry, &rw, &rh);
        bool hit = !(rx + rw < x1 || rx > x2 || ry + rh < y1 || ry > y2);
        t->dl.all[t->dl.vis[i]].selected = hit;
    }
}

static int app_chooser_hit_row(const AppUI *ui, double x, double y) {
    double list_y = ui->ov_y + 90.0, list_h = ui->ov_h - 168.0;
    if (x < ui->ov_x + 10 || x > ui->ov_x + ui->ov_w - 10 || y < list_y || y >= list_y + list_h) return -1;
    double ry = list_y + 4.0 - ui->app_scroll_y;
    int idx = 0;
    if (ui->app_rec_count > 0) {
        ry += 22.0;
        for (int i = 0; i < ui->app_rec_count; i++, idx++) {
            if (y >= ry && y < ry + 28.0) return idx;
            ry += 30.0;
        }
        ry += 34.0;
    }
    for (int i = 0; i < ui->app_all_count; i++, idx++) {
        if (y >= ry && y < ry + 28.0) return idx;
        ry += 30.0;
    }
    return -1;
}

static WlCursorKind overlay_cursor(AppUI *ui, double x, double y) {
    if (ui->overlay == OVERLAY_SORT || ui->overlay == OVERLAY_CHOOSER_FILTER) {
        if (x >= ui->ov_x && x <= ui->ov_x + ui->ov_w && y >= ui->ov_y && y <= ui->ov_y + ui->ov_h)
            return CURSOR_POINTER;
        return CURSOR_DEFAULT;
    }
    if (ui->overlay == OVERLAY_PROPS) {
        if (x >= ui->ov_x + ui->ov_w - 36 && x <= ui->ov_x + ui->ov_w - 8 && y >= ui->ov_y + 8 && y <= ui->ov_y + 36)
            return CURSOR_POINTER;
        if (ui->props.openwith_y > 0.0 && x >= ui->ov_x + 114 && x <= ui->ov_x + ui->ov_w - 18 &&
            y >= ui->props.openwith_y - 12 && y <= ui->props.openwith_y + 12)
            return CURSOR_POINTER;
        if (ui->props.target_y > 0.0 && x >= ui->ov_x + 114 && x <= ui->ov_x + ui->ov_w - 18 &&
            y >= ui->props.target_y - 12 && y <= ui->props.target_y + 12)
            return CURSOR_POINTER;
        return CURSOR_DEFAULT;
    }
    if (ui->overlay == OVERLAY_SETTINGS) {
        if (x >= ui->ov_x + ui->ov_w - 36 && x <= ui->ov_x + ui->ov_w - 8 && y >= ui->ov_y + 8 && y <= ui->ov_y + 36)
            return CURSOR_POINTER;
        if (x >= ui->ov_x + 160 && x <= ui->ov_x + ui->ov_w - 16 &&
            y >= ui->ov_y + 52 && y <= ui->ov_y + ui->ov_h - 10)
            return CURSOR_POINTER;
        return CURSOR_DEFAULT;
    }
    if (ui->overlay == OVERLAY_APP_CHOOSER) {
        if (x >= ui->ov_x + 14 && x <= ui->ov_x + ui->ov_w - 14 && y >= ui->ov_y + 52 && y <= ui->ov_y + 82)
            return CURSOR_TEXT;
        if (app_chooser_hit_row(ui, x, y) >= 0) return CURSOR_POINTER;
        if (y >= ui->ov_y + ui->ov_h - 74.0 && y <= ui->ov_y + ui->ov_h) return CURSOR_POINTER;
        if (x >= ui->ov_x + ui->ov_w - 34 && y <= ui->ov_y + 40) return CURSOR_POINTER;
        return CURSOR_DEFAULT;
    }
    if (ui->overlay == OVERLAY_NEW_FOLDER || ui->overlay == OVERLAY_NEW_FILE ||
        ui->overlay == OVERLAY_LUKS_PASS || ui->overlay == OVERLAY_ARC_PASS) {
        if (x >= ui->ov_x + 18 && x <= ui->ov_x + ui->ov_w - 18 && y >= ui->ov_y + 56 && y <= ui->ov_y + 86)
            return CURSOR_TEXT;
        if (y >= ui->ov_y + 92 && y <= ui->ov_y + 126 && x >= ui->ov_x + ui->ov_w - 184 && x <= ui->ov_x + ui->ov_w - 14)
            return CURSOR_POINTER;
        return CURSOR_DEFAULT;
    }
    if (ui->overlay == OVERLAY_CONFIRM_DELETE || ui->overlay == OVERLAY_CONFIRM_EMPTY_TRASH ||
        ui->overlay == OVERLAY_CONFIRM_CLOSE || ui->overlay == OVERLAY_CONFIRM_OVERWRITE) {
        if (y >= ui->ov_y + 72 && y <= ui->ov_y + 104 && x >= ui->ov_x + ui->ov_w - 220 && x <= ui->ov_x + ui->ov_w - 14)
            return CURSOR_POINTER;
        return CURSOR_DEFAULT;
    }
    if (ui->overlay == OVERLAY_CONFLICT) {
        if ((y >= ui->ov_y + 66 && y <= ui->ov_y + 88 && x >= ui->ov_x + 16 && x <= ui->ov_x + 180) ||
            (y >= ui->ov_y + 104 && y <= ui->ov_y + 136 && x >= ui->ov_x + 16 && x <= ui->ov_x + ui->ov_w - 14))
            return CURSOR_POINTER;
        return CURSOR_DEFAULT;
    }
    return CURSOR_DEFAULT;
}

static void on_motion(WlWin *w, double x, double y, bool ctrl, bool shift, void *ud) {
    (void)ctrl; (void)shift;
    AppUI *ui = ud;
    ui->mx = x;
    ui->my = y;

    if (ui->resizing_sidebar) {
        double nw = x;
        if (nw < SIDEBAR_MIN) nw = SIDEBAR_MIN;
        if (nw > SIDEBAR_MAX) nw = SIDEBAR_MAX;
        ui->sidebar_w = floor(nw);
        clamp_scroll(ui, cur_tab(ui));
        request_redraw(ui);
        return;
    }

    if (ui->dragging_sb) {
        Tab *t = cur_tab(ui);
        double vy = vp_y(ui), vh = vp_h(ui), tot = content_total_h(ui, t);
        double thumb_h = fmax(28.0, (vh / tot) * (vh - 12.0));
        double track = vh - 12.0 - thumb_h;
        if (track > 1.0 && tot > vh) {
            double frac = (y - (vy + 6.0) - ui->sb_drag_offset) / track;
            if (frac < 0.0) frac = 0.0;
            if (frac > 1.0) frac = 1.0;
            t->scroll_y = t->target_scroll_y = frac * (tot - vh);
            request_redraw(ui);
        }
        return;
    }

    if (ui->mouse_down_vp && !ui->dnd_started) {
        double dist = hypot(x - ui->down_x, y - ui->down_y);
        if (dist > 7.0) {
            Tab *t = cur_tab(ui);
            if (ui->down_item >= 0 && !t->dl.is_trash && !ui->is_chooser) {
                ui->dnd_started = true;
                ui->mouse_down_vp = false;
                char **paths = NULL;
                int cnt = t->arc ? arc_stage_selected_to_tmp(ui, t, &paths)
                                 : collect_selected_paths(t, &paths, false);
                if (cnt > 0) {
                    char badge[64];
                    if (cnt == 1) {
                        const char *b = strrchr(paths[0], '/');
                        snprintf(badge, sizeof(badge), "%s", b ? b + 1 : paths[0]);
                    } else {
                        snprintf(badge, sizeof(badge), "%d items", cnt);
                    }
                    wl_win_start_drag_files(w, paths, cnt, badge);
                    free_paths(paths, cnt);
                }
                return;
            } else if (ui->down_item < 0) {
                ui->marquee_active = true;
            }
        }
    }

    if (ui->marquee_active) {
        update_marquee_selection(ui);
        request_redraw(ui);
        return;
    }

    if (ui->overlay == OVERLAY_CTX) {
        int nh = -1;
        double iy = ui->ov_y + 6.0;
        double sub_y = iy;
        for (int i = 0; i < ui->ctx_count; i++) {
            if (ui->ctx_items[i].has_sub) sub_y = iy;
            if (x >= ui->ov_x && x <= ui->ov_x + ui->ov_w && y >= iy && y < iy + 28.0) {
                nh = i;
                ui->open_with_shown = ui->ctx_items[i].has_sub;
            }
            iy += 28.0 + (ui->ctx_items[i].sep_after ? 9.0 : 0.0);
        }
        if (nh >= 0) ui->ctx_hover = nh;

        bool in_sub = false;
        if (ui->open_with_shown) {
            double sw = 216.0;
            double sh = 12.0 + (double)ui->open_with_count * 28.0 + (ui->open_with_count > 0 ? 9.0 : 0.0) + 28.0;
            double sx = ui->ov_x + ui->ov_w + 4.0;
            if (sx + sw > (double)ui->win_w - 8.0) sx = ui->ov_x - sw - 4.0;
            double sy = sub_y - 6.0;
            if (sy + sh > (double)ui->win_h - 8.0) sy = (double)ui->win_h - sh - 8.0;
            if (sy < 8.0) sy = 8.0;
            ui->open_with_hover = -1;
            if (x >= sx && x <= sx + sw && y >= sy + 6.0 && y < sy + sh - 6.0) {
                in_sub = true;
                double ay = sy + 6.0;
                for (int i = 0; i < ui->open_with_count; i++) {
                    if (y >= ay && y < ay + 28.0) { ui->open_with_hover = i; break; }
                    ay += 28.0;
                }
                if (ui->open_with_count > 0) ay += 9.0;
                if (y >= ay && y < ay + 28.0) ui->open_with_hover = ui->open_with_count;
            }
        }
        wl_win_set_cursor(w, (nh >= 0 || in_sub) ? CURSOR_POINTER : CURSOR_DEFAULT);
        request_redraw(ui);
        return;
    }

    if (ui->overlay != OVERLAY_NONE) {
        if (ui->overlay == OVERLAY_APP_CHOOSER) {
            ui->app_hover_idx = app_chooser_hit_row(ui, x, y);
        }
        wl_win_set_cursor(w, overlay_cursor(ui, x, y));
        request_redraw(ui);
        return;
    }

    int old_item = ui->hover_item, old_pl = ui->hover_place, old_dev = ui->hover_dev;
    int old_hdr = ui->hover_hdr_btn, old_arc = ui->hover_arc_btn, old_cr = ui->hover_crumb, old_tab = ui->hover_tab;
    bool old_sp = ui->hover_split, old_ej = ui->hover_dev_eject;

    ui->hover_item = -1;
    ui->hover_place = -1;
    ui->hover_dev = -1;
    ui->hover_dev_eject = false;
    ui->hover_hdr_btn = 0;
    ui->hover_arc_btn = 0;
    ui->hover_crumb = -1;
    ui->hover_tab = -1;
    ui->hover_tab_close = false;
    ui->hover_tab_add = false;
    ui->hover_split = false;

    WlCursorKind ck = CURSOR_DEFAULT;
    double top = body_top_y(ui), bot = body_bot_y(ui);

    if (y < HEADER_H) {
        HdrRightLayout hl = header_right_layout(ui, NULL);
        if (x >= 12 && x < 36) { ui->hover_hdr_btn = 1; ck = CURSOR_POINTER; }
        else if (x >= 40 && x < 64) { ui->hover_hdr_btn = 2; ck = CURSOR_POINTER; }
        else if (x >= 68 && x < 92) { ui->hover_hdr_btn = 3; ck = CURSOR_POINTER; }
        else if (hl.extra_id && x >= hl.extra_x0 && x <= hl.extra_x1) { ui->hover_hdr_btn = hl.extra_id; ck = CURSOR_POINTER; }
        else if (x >= hl.list_x0 && x <= hl.list_x1) { ui->hover_hdr_btn = 6; ck = CURSOR_POINTER; }
        else if (x >= hl.grid_x0 && x <= hl.grid_x1) { ui->hover_hdr_btn = 5; ck = CURSOR_POINTER; }
        else if (x >= hl.sort_x0 && x <= hl.sort_x1) { ui->hover_hdr_btn = 4; ck = CURSOR_POINTER; }
        else if (x > (ui->is_archive_win ? 100.0 : ui->sidebar_w + 10.0) && x < hl.right_limit) {
            Crumb crumbs[16];
            int nc = build_crumbs(ui, NULL, cur_tab(ui), crumbs, 16);
            for (int i = 0; i < nc; i++) {
                if (x >= crumbs[i].x - 4 && x <= crumbs[i].x + crumbs[i].w) {
                    ui->hover_crumb = i;
                    if (i < nc - 1) ck = CURSOR_POINTER;
                    break;
                }
            }
            if (ui->hover_crumb < 0 && !ui->is_archive_win) ck = CURSOR_TEXT;
        }
    } else if (!ui->is_chooser && !ui->is_archive_win && ui->tab_count >= 2 && y < top) {
        double tx = 10.0;
        double tw = fmin(164.0, ((double)ui->win_w - 54.0) / (double)ui->tab_count - 4.0);
        if (tw < 84.0) tw = 84.0;
        for (int i = 0; i < ui->tab_count; i++) {
            if (x >= tx && x < tx + tw) {
                ui->hover_tab = i;
                ui->hover_tab_close = (x >= tx + tw - 24.0);
                ck = CURSOR_POINTER;
                break;
            }
            tx += tw + 4.0;
        }
        if (ui->hover_tab < 0 && x >= tx && x < tx + 26.0) {
            ui->hover_tab_add = true;
            ck = CURSOR_POINTER;
        }
    } else if (!ui->is_archive_win && y >= top && y < bot && fabs(x - ui->sidebar_w) <= 4.0) {
        ui->hover_split = true;
        ck = CURSOR_COL_RESIZE;
    } else if (!ui->is_archive_win && x < ui->sidebar_w && y >= top && y < bot) {
        double sy = top + 34.0 - ui->sidebar_scroll_y;
        for (int i = 0; i < ui->places.count; i++) {
            if (y >= sy && y < sy + 28.0) { ui->hover_place = i; ck = CURSOR_POINTER; break; }
            sy += 30.0;
        }
        int ndev = udisks_count(ui->udisks);
        if (ui->hover_place < 0 && ndev > 0) {
            sy += 44.0;
            for (int i = 0; i < ndev; i++) {
                if (y >= sy && y < sy + 28.0) {
                    ui->hover_dev = i;
                    const UdisksDev *d = udisks_get(ui->udisks, i);
                    ui->hover_dev_eject = (d && d->is_mounted && !d->is_root && x >= ui->sidebar_w - 32.0);
                    ck = CURSOR_POINTER;
                    break;
                }
                sy += 30.0;
            }
        }
    } else if (has_arc_bar(ui) && x >= vp_x(ui) && y >= top && y < top + ARCBAR_H) {
        for (int i = 0; i < 4; i++) {
            if (ui->arc_btns[i].visible &&
                x >= ui->arc_btns[i].x && x <= ui->arc_btns[i].x + ui->arc_btns[i].w &&
                y >= ui->arc_btns[i].y && y <= ui->arc_btns[i].y + ui->arc_btns[i].h) {
                ui->hover_arc_btn = ui->arc_btns[i].id;
                ck = CURSOR_POINTER;
                break;
            }
        }
    } else if (ui->is_chooser && y >= (double)ui->win_h - CHOOSER_BAR_H) {
        if (ui->chooser.mode == CHOOSER_SAVE && x >= 56.0 && x < (double)ui->win_w - 220.0) ck = CURSOR_TEXT;
        else if (x >= (double)ui->win_w - 380.0) ck = CURSOR_POINTER;
        request_redraw(ui);
    } else if (x >= vp_x(ui) && y >= vp_y(ui) && y < bot) {
        ui->hover_item = hit_test_item(ui, cur_tab(ui), x, y);
        if (ui->hover_item >= 0 || x >= (double)ui->win_w - 12.0) ck = CURSOR_POINTER;
    }

    wl_win_set_cursor(w, ck);
    if (old_item != ui->hover_item || old_pl != ui->hover_place || old_dev != ui->hover_dev ||
        old_hdr != ui->hover_hdr_btn || old_arc != ui->hover_arc_btn || old_cr != ui->hover_crumb ||
        old_tab != ui->hover_tab || old_sp != ui->hover_split || old_ej != ui->hover_dev_eject) {
        request_redraw(ui);
    }
}

static void on_leave(WlWin *w, void *ud) {
    (void)w;
    AppUI *ui = ud;
    ui->hover_item = -1;
    ui->hover_place = -1;
    ui->hover_dev = -1;
    ui->hover_hdr_btn = 0;
    ui->hover_arc_btn = 0;
    ui->hover_crumb = -1;
    ui->hover_split = false;
    request_redraw(ui);
}

static void on_scroll(WlWin *w, double x, double y, double dy, bool is_touchpad, bool ctrl, void *ud) {
    AppUI *ui = ud;
    if (ui->overlay == OVERLAY_APP_CHOOSER) {
        double list_h = ui->ov_h - 168.0;
        double tot = (double)(ui->app_rec_count + ui->app_all_count) * 30.0 + (ui->app_rec_count > 0 ? 56.0 : 8.0);
        double max_s = fmax(0.0, tot - list_h);
        ui->app_scroll_y += dy * (is_touchpad ? 1.5 : 4.0);
        if (ui->app_scroll_y < 0.0) ui->app_scroll_y = 0.0;
        if (ui->app_scroll_y > max_s) ui->app_scroll_y = max_s;
        request_redraw(ui);
        return;
    }
    if (ui->overlay != OVERLAY_NONE) return;

    if (!ui->is_archive_win && x < ui->sidebar_w && y >= body_top_y(ui) && y < body_bot_y(ui)) {
        ui->sidebar_scroll_y += dy * (is_touchpad ? 1.5 : 4.0);
        clamp_sidebar_scroll(ui);
        request_redraw(ui);
        return;
    }

    if (ctrl) {
        int dir = (dy < 0) ? 1 : -1;
        if (ui->list_mode) {
            int ns = list_step_size(ui->list_icon_sz, dir);
            if (ns != ui->list_icon_sz) {
                ui->list_icon_sz = ns;
                thumbs_invalidate_queue(ui->thumbs);
                clamp_scroll(ui, cur_tab(ui));
                state_save(ui);
                request_redraw(ui);
            }
        } else {
            int ns = ui->grid_icon_sz + dir * 16;
            if (ns < 64) ns = 64;
            if (ns > 128) ns = 128;
            if (ns != ui->grid_icon_sz) {
                ui->grid_icon_sz = ns;
                thumbs_invalidate_queue(ui->thumbs);
                clamp_scroll(ui, cur_tab(ui));
                state_save(ui);
                request_redraw(ui);
            }
        }
        return;
    }

    Tab *t = cur_tab(ui);
    if (is_touchpad) {
        /* 1:1 immediate finger scroll — zero spring lag */
        t->target_scroll_y += dy * 1.5;
        t->scroll_y = t->target_scroll_y;
        clamp_scroll(ui, t);
        if (x >= vp_x(ui) && y >= vp_y(ui) && y < body_bot_y(ui)) {
            ui->hover_item = hit_test_item(ui, t, x, y);
        }
        wl_win_set_animating(w, false);
        request_redraw(ui);
    } else {
        /* Discrete mouse wheel — VSync-paced smooth deceleration */
        t->target_scroll_y += dy * 4.8;
        clamp_scroll(ui, t);
        wl_win_set_animating(w, true);
    }
}

static void handle_overlay_click(AppUI *ui, double x, double y, uint32_t button) {
    Tab *t = cur_tab(ui);
    if (ui->overlay == OVERLAY_SORT) {
        if (x < ui->ov_x || x > ui->ov_x + ui->ov_w || y < ui->ov_y || y > ui->ov_y + ui->ov_h) {
            ui->overlay = OVERLAY_NONE;
            request_redraw(ui);
            return;
        }
        double iy = ui->ov_y + 6.0;
        for (int i = 0; i < 4; i++) {
            if (y >= iy && y < iy + 28.0) {
                t->dl.sort_mode = (SortMode)i;
                sync_view_prefs_to_tabs(ui);
                ui->overlay = OVERLAY_NONE;
                request_redraw(ui);
                return;
            }
            iy += 28.0;
        }
        iy += 9.0;
        for (int i = 0; i < 3; i++) {
            if (y >= iy && y < iy + 28.0) {
                if (i == 0) t->dl.sort_asc = !t->dl.sort_asc;
                else if (i == 1) t->dl.dirs_first = !t->dl.dirs_first;
                else if (i == 2) t->dl.show_hidden = !t->dl.show_hidden;
                sync_view_prefs_to_tabs(ui);
                ui->overlay = OVERLAY_NONE;
                request_redraw(ui);
                return;
            }
            iy += 28.0;
        }
        return;
    }

    if (ui->overlay == OVERLAY_CHOOSER_FILTER) {
        if (x < ui->ov_x || x > ui->ov_x + ui->ov_w || y < ui->ov_y || y > ui->ov_y + ui->ov_h) {
            ui->overlay = OVERLAY_NONE;
            request_redraw(ui);
            return;
        }
        int idx = (int)((y - (ui->ov_y + 6.0)) / 28.0);
        if (idx >= 0 && idx < ui->chooser.filter_count) {
            ui->chooser.active_filter = idx;
            rebuild_tab_view(ui, t);
            clamp_scroll(ui, t);
        }
        ui->overlay = OVERLAY_NONE;
        request_redraw(ui);
        return;
    }

    if (ui->overlay == OVERLAY_CTX) {
        if (ui->open_with_shown && ui->open_with_hover >= 0) {
            if (ui->open_with_hover == ui->open_with_count) {
                exec_ctx_action(ui, CTX_ACT_OPEN_WITH_OTHER);
                return;
            }
            if (ui->open_with_hover < ui->open_with_count) {
                DesktopApp chosen = ui->open_with_apps[ui->open_with_hover];
                if (button == BTN_RIGHT && t->focus_idx >= 0 && (size_t)t->focus_idx < t->dl.vis_count) {
                    const char *m = t->dl.all[t->dl.vis[t->focus_idx]].mime;
                    if (mime_set_default(ui->mime, m, chosen.desktop_id)) {
                        ui->open_with_count = mime_apps_for_type(ui->mime, m, ui->open_with_apps, 10);
                        char msg[160];
                        snprintf(msg, sizeof(msg), "Default set to %s", chosen.name);
                        show_toast(ui, msg, false);
                    }
                    request_redraw(ui);
                    return;
                }
                char **paths = NULL;
                int cnt = collect_selected_paths(t, &paths, false);
                if (cnt > 0) {
                    mime_launch_app(&chosen, (const char **)paths, cnt);
                    free_paths(paths, cnt);
                }
                ui->overlay = OVERLAY_NONE;
                if (ui->win) wl_win_set_cursor(ui->win, CURSOR_DEFAULT);
                request_redraw(ui);
                return;
            }
        }
        if (x < ui->ov_x || x > ui->ov_x + ui->ov_w || y < ui->ov_y || y > ui->ov_y + ui->ov_h) {
            ui->overlay = OVERLAY_NONE;
            if (ui->win) wl_win_set_cursor(ui->win, CURSOR_DEFAULT);
            request_redraw(ui);
            return;
        }
        double iy = ui->ov_y + 6.0;
        for (int i = 0; i < ui->ctx_count; i++) {
            if (y >= iy && y < iy + 28.0) {
                if (!ui->ctx_items[i].has_sub) exec_ctx_action(ui, ui->ctx_items[i].action);
                return;
            }
            iy += 28.0 + (ui->ctx_items[i].sep_after ? 9.0 : 0.0);
        }
        return;
    }

    if (ui->overlay == OVERLAY_PROPS) {
        if (x < ui->ov_x || x > ui->ov_x + ui->ov_w || y < ui->ov_y || y > ui->ov_y + ui->ov_h ||
            (x >= ui->ov_x + ui->ov_w - 38 && y <= ui->ov_y + 40)) {
            ops_dir_stats_cancel(ui->ops);
            ui->props.scanning = false;
            ui->overlay = OVERLAY_NONE;
            if (ui->win) wl_win_set_cursor(ui->win, CURSOR_DEFAULT);
            request_redraw(ui);
            return;
        }
        if (ui->props.openwith_y > 0.0 && x >= ui->ov_x + 114 && x <= ui->ov_x + ui->ov_w - 18 &&
            y >= ui->props.openwith_y - 12 && y <= ui->props.openwith_y + 12) {
            open_app_chooser(ui, ui->props.mime, true, false);
            return;
        }
        if (ui->props.target_y > 0.0 && x >= ui->ov_x + 114 && x <= ui->ov_x + ui->ov_w - 18 &&
            y >= ui->props.target_y - 12 && y <= ui->props.target_y + 12) {
            char p[PATH_MAX];
            snprintf(p, sizeof(p), "%s", ui->props.full_path);
            ops_dir_stats_cancel(ui->ops);
            ui->props.scanning = false;
            ui->overlay = OVERLAY_NONE;
            go_to_symlink_target(ui, p);
            return;
        }
        return;
    }

    if (ui->overlay == OVERLAY_SETTINGS) {
        if (x < ui->ov_x || x > ui->ov_x + ui->ov_w || y < ui->ov_y || y > ui->ov_y + ui->ov_h ||
            (x >= ui->ov_x + ui->ov_w - 38 && y <= ui->ov_y + 40)) {
            ui->overlay = OVERLAY_NONE;
            if (ui->win) wl_win_set_cursor(ui->win, CURSOR_DEFAULT);
            request_redraw(ui);
            return;
        }
        double ry = ui->ov_y + 66.0;
        static const int nopts[6] = { 2, 2, 5, 4, 2, 2 };
        static const int lszs[4] = { 18, 24, 32, 40 };
        for (int row = 0; row < 6; row++) {
            if (y >= ry - 14.0 && y <= ry + 14.0) {
                for (int k = 0; k < nopts[row]; k++) {
                    if (x >= ui->set_seg_x0[row][k] && x <= ui->set_seg_x1[row][k]) {
                        if (row == 0) ui->pref_startup_last = (k == 0);
                        else if (row == 1) { ui->list_mode = (k == 1); clamp_scroll(ui, t); }
                        else if (row == 2) {
                            ui->grid_icon_sz = 64 + k * 16;
                            thumbs_invalidate_queue(ui->thumbs);
                            clamp_scroll(ui, t);
                        } else if (row == 3) {
                            ui->list_icon_sz = lszs[k];
                            thumbs_invalidate_queue(ui->thumbs);
                            clamp_scroll(ui, t);
                        }
                        else if (row == 4) ui->pref_single_click = (k == 1);
                        else if (row == 5) ui->pref_arc_browse = (k == 0);
                        state_save(ui);
                        request_redraw(ui);
                        return;
                    }
                }
            }
            ry += 32.0;
        }
        ry += 8.0;
        for (int i = 0; i < 3; i++) {
            if (y >= ry - 14.0 && y <= ry + 14.0 && x >= ui->ov_x + 18.0 && x <= ui->ov_x + ui->ov_w - 14.0) {
                if (i == 0) { t->dl.dirs_first = !t->dl.dirs_first; sync_view_prefs_to_tabs(ui); }
                else if (i == 1) { t->dl.show_hidden = !t->dl.show_hidden; sync_view_prefs_to_tabs(ui); clamp_scroll(ui, t); }
                else if (i == 2) { ui->pref_confirm_delete = !ui->pref_confirm_delete; state_save(ui); }
                request_redraw(ui);
                return;
            }
            ry += 32.0;
        }
        ry += 10.0;
        double clr_x = ui->ov_x + ui->ov_w - 18.0 - 54.0;
        if (y >= ry - 14.0 && y <= ry + 14.0 && x >= clr_x && x <= ui->ov_x + ui->ov_w - 16.0) {
            thumbs_clear_cache(ui->thumbs);
            thumbs_cache_stats(ui->thumbs, &ui->cache_bytes, &ui->cache_files);
            show_toast(ui, "Thumbnail cache cleared", false);
            request_redraw(ui);
        }
        return;
    }

    if (ui->overlay == OVERLAY_APP_CHOOSER) {
        if (x < ui->ov_x || x > ui->ov_x + ui->ov_w || y < ui->ov_y || y > ui->ov_y + ui->ov_h ||
            (x >= ui->ov_x + ui->ov_w - 34 && y <= ui->ov_y + 40)) {
            ui->overlay = ui->app_launch_after ? OVERLAY_NONE : OVERLAY_PROPS;
            request_redraw(ui);
            return;
        }
        int row = app_chooser_hit_row(ui, x, y);
        if (row >= 0) {
            ui->app_sel_idx = row;
            request_redraw(ui);
            return;
        }
        double fy = ui->ov_y + ui->ov_h - 74.0;
        if (y >= fy + 4 && y <= fy + 32 && x >= ui->ov_x + 14 && x <= ui->ov_x + ui->ov_w - 14) {
            ui->app_set_default = !ui->app_set_default;
            request_redraw(ui);
            return;
        }
        if (y >= fy + 36 && y <= fy + 68) {
            if (x >= ui->ov_x + ui->ov_w - 98 && x <= ui->ov_x + ui->ov_w - 16) {
                commit_app_chooser(ui);
            } else if (x >= ui->ov_x + ui->ov_w - 180 && x <= ui->ov_x + ui->ov_w - 104) {
                ui->overlay = ui->app_launch_after ? OVERLAY_NONE : OVERLAY_PROPS;
                request_redraw(ui);
            }
        }
        return;
    }

    if (ui->overlay == OVERLAY_NEW_FOLDER || ui->overlay == OVERLAY_NEW_FILE ||
        ui->overlay == OVERLAY_LUKS_PASS || ui->overlay == OVERLAY_ARC_PASS) {
        double bx = ui->ov_x + ui->ov_w - 98, by = ui->ov_y + 96;
        if (x >= bx && x <= bx + 80 && y >= by && y <= by + 28) {
            if (ui->overlay == OVERLAY_NEW_FOLDER && ui->modal_te.buf[0]) {
                char np[PATH_MAX], err[256] = {0};
                if (!ops_mkdir_sync(t->dl.path, ui->modal_te.buf, np, sizeof(np), err, sizeof(err)))
                    show_toast(ui, err, true);
                else reload_current_tab(ui);
            } else if (ui->overlay == OVERLAY_NEW_FILE && ui->modal_te.buf[0]) {
                char np[PATH_MAX], err[256] = {0};
                if (!ops_mkfile_sync(t->dl.path, ui->modal_te.buf, np, sizeof(np), err, sizeof(err)))
                    show_toast(ui, err, true);
                else reload_current_tab(ui);
            } else if (ui->overlay == OVERLAY_LUKS_PASS && ui->modal_te.buf[0]) {
                udisks_unlock_and_mount_async(ui->udisks, ui->modal_obj_path, ui->modal_te.buf,
                                              on_udisks_mount_done, ui);
                show_toast(ui, "Unlocking...", false);
            } else if (ui->overlay == OVERLAY_ARC_PASS && ui->modal_te.buf[0]) {
                char pw[256];
                snprintf(pw, sizeof(pw), "%.255s", ui->modal_te.buf);
                te_clear(&ui->modal_te);
                ui->overlay = OVERLAY_NONE;
                if (ui->arc_pass_member[0]) {
                    snprintf(t->arc_pass, sizeof(t->arc_pass), "%.255s", pw);
                    char tmp[PATH_MAX], err[256] = {0};
                    bool np = false;
                    if (arc_extract_member_preview(ui->arc_pass_path, ui->arc_pass_member, pw,
                                                   tmp, sizeof(tmp), &np, err, sizeof(err))) {
                        const char *m = mime_detect(ui->mime, tmp, ui->arc_pass_member, false);
                        mime_open_file(ui->mime, tmp, m);
                    } else {
                        show_toast(ui, err[0] ? err : "Wrong passphrase", true);
                    }
                } else {
                    open_archive_in_tab(ui, t, ui->arc_pass_path, "", pw, true);
                }
                request_redraw(ui);
                return;
            }
            te_clear(&ui->modal_te);
            ui->overlay = OVERLAY_NONE;
            request_redraw(ui);
        } else if ((x >= ui->ov_x + ui->ov_w - 180 && x <= ui->ov_x + ui->ov_w - 104 && y >= by && y <= by + 28) ||
                   x < ui->ov_x || x > ui->ov_x + ui->ov_w || y < ui->ov_y || y > ui->ov_y + ui->ov_h) {
            te_clear(&ui->modal_te);
            ui->overlay = OVERLAY_NONE;
            request_redraw(ui);
        }
        return;
    }

    if (ui->overlay == OVERLAY_CONFIRM_DELETE || ui->overlay == OVERLAY_CONFIRM_EMPTY_TRASH ||
        ui->overlay == OVERLAY_CONFIRM_CLOSE || ui->overlay == OVERLAY_CONFIRM_OVERWRITE) {
        double by = ui->ov_y + 74;
        if (x >= ui->ov_x + ui->ov_w - 134 && x <= ui->ov_x + ui->ov_w - 14 && y >= by && y <= by + 28) {
            if (ui->overlay == OVERLAY_CONFIRM_EMPTY_TRASH) {
                ops_start(ui->ops, OP_EMPTY_TRASH, NULL, 0, NULL);
            } else if (ui->overlay == OVERLAY_CONFIRM_CLOSE) {
                ops_cancel(ui->ops);
                ui->overlay = OVERLAY_NONE;
                if (ui->win) wl_win_close(ui->win);
                return;
            } else if (ui->overlay == OVERLAY_CONFIRM_OVERWRITE) {
                char *p[1] = { ui->pending_save_path };
                ui->overlay = OVERLAY_NONE;
                chooser_accept_paths(ui, p, 1);
                return;
            } else {
                do_delete_perm_now(ui);
            }
            ui->overlay = OVERLAY_NONE;
            request_redraw(ui);
        } else if ((x >= ui->ov_x + ui->ov_w - 220 && x <= ui->ov_x + ui->ov_w - 136 && y >= by && y <= by + 28) ||
                   x < ui->ov_x || x > ui->ov_x + ui->ov_w || y < ui->ov_y || y > ui->ov_y + ui->ov_h) {
            ui->overlay = OVERLAY_NONE;
            request_redraw(ui);
        }
        return;
    }

    if (ui->overlay == OVERLAY_CONFLICT) {
        if (x >= ui->ov_x + 16 && x <= ui->ov_x + 180 && y >= ui->ov_y + 66 && y <= ui->ov_y + 88) {
            ui->conflict_apply_all = !ui->conflict_apply_all;
            request_redraw(ui);
            return;
        }
        if (y >= ui->ov_y + 106 && y <= ui->ov_y + 134) {
            ConflictChoice ch = CONFLICT_PENDING;
            if (x >= ui->ov_x + 18 && x <= ui->ov_x + 104) ch = CONFLICT_OVERWRITE;
            else if (x >= ui->ov_x + 114 && x <= ui->ov_x + 200) ch = CONFLICT_RENAME;
            else if (x >= ui->ov_x + 210 && x <= ui->ov_x + 296) ch = CONFLICT_SKIP;
            else if (x >= ui->ov_x + ui->ov_w - 78) ch = CONFLICT_CANCEL;
            if (ch != CONFLICT_PENDING) {
                ops_resolve_conflict(ui->ops, ch, ui->conflict_apply_all);
                ui->overlay = OVERLAY_NONE;
                request_redraw(ui);
            }
        }
    }
}

static void on_button(WlWin *w, double x, double y, uint32_t button, bool pressed,
                      bool is_dblclick, bool ctrl, bool shift, bool alt, void *ud) {
    (void)alt;
    AppUI *ui = ud;
    ui->mx = x;
    ui->my = y;

    if (pressed && button == BTN_SIDE)  { go_back(ui); return; }
    if (pressed && button == BTN_EXTRA) { go_forward(ui); return; }

    if (!pressed) {
        if (ui->resizing_sidebar) { ui->resizing_sidebar = false; state_save(ui); }
        ui->dragging_sb = false;
        ui->mouse_down_vp = false;
        ui->dnd_started = false;
        if (ui->marquee_active) {
            ui->marquee_active = false;
            request_redraw(ui);
        }
        return;
    }

    if (ui->renaming) commit_inline_rename(ui);
    if (ui->editing_path && y >= HEADER_H) {
        ui->editing_path = false;
        request_redraw(ui);
    }

    if (ui->overlay != OVERLAY_NONE) {
        if (ui->overlay == OVERLAY_APP_CHOOSER && is_dblclick && app_chooser_hit_row(ui, x, y) >= 0) {
            ui->app_sel_idx = app_chooser_hit_row(ui, x, y);
            commit_app_chooser(ui);
            return;
        }
        handle_overlay_click(ui, x, y, button);
        return;
    }

    Tab *t = cur_tab(ui);
    double top = body_top_y(ui), bot = body_bot_y(ui);

    /* Chooser bottom action bar clicks */
    if (ui->is_chooser && y >= (double)ui->win_h - CHOOSER_BAR_H && button == BTN_LEFT) {
        double ww = (double)ui->win_w;
        const char *accept = ui->chooser.accept_label[0] ? ui->chooser.accept_label
                             : (ui->chooser.mode == CHOOSER_SAVE ? "Save"
                             : (ui->chooser.mode == CHOOSER_OPEN_DIR ? "Select Folder" : "Open"));
        double acc_w = fmax(86.0, (double)strlen(accept) * 8.0 + 28.0);
        double acc_x = ww - 14.0 - acc_w;
        double can_x = acc_x - 8.0 - 74.0;

        if (x >= acc_x && x <= acc_x + acc_w) { chooser_try_accept(ui); return; }
        if (x >= can_x && x <= can_x + 74.0) { wl_win_close(w); return; }
        if (ui->chooser.filter_count > 0 && ui->chooser.mode != CHOOSER_OPEN_DIR &&
            x >= can_x - 190.0 && x < can_x - 10.0) {
            ui->overlay = OVERLAY_CHOOSER_FILTER;
            request_redraw(ui);
            return;
        }
        if (ui->chooser.mode == CHOOSER_SAVE && x >= 56.0 && x < can_x - 190.0) {
            ui->save_te_focused = true;
            request_redraw(ui);
        }
        return;
    }
    if (ui->is_chooser && ui->chooser.mode == CHOOSER_SAVE) ui->save_te_focused = false;

    /* Status bar cancel / close click */
    if (has_status_bar(ui) && y >= bot && y < bot + FOOT_H) {
        if (x >= (double)ui->win_w - 38.0) {
            if (ui->op_prog.active) ops_cancel(ui->ops);
            else if (ui->filter_active) {
                ui->filter_active = false;
                te_clear(&ui->filter_te);
                t->dl.filter[0] = '\0';
                if (t->dl.is_search) reload_current_tab(ui);
                else rebuild_tab_view(ui, t);
            }
            request_redraw(ui);
        }
        return;
    }

    /* Header bar clicks */
    if (y < HEADER_H && button == BTN_LEFT) {
        if (ui->hover_hdr_btn == 1) { go_back(ui); return; }
        if (ui->hover_hdr_btn == 2) { go_forward(ui); return; }
        if (ui->hover_hdr_btn == 3) { go_up(ui); return; }
        if (ui->hover_hdr_btn == 4) { ui->overlay = OVERLAY_SORT; request_redraw(ui); return; }
        if (ui->hover_hdr_btn == 5) { ui->list_mode = false; clamp_scroll(ui, t); state_save(ui); request_redraw(ui); return; }
        if (ui->hover_hdr_btn == 6) { ui->list_mode = true; clamp_scroll(ui, t); state_save(ui); request_redraw(ui); return; }
        if (ui->hover_hdr_btn == 7) { open_settings(ui); return; }
        if (ui->hover_hdr_btn == 8 && !t->dl.is_trash) {
            ui->overlay = OVERLAY_NEW_FOLDER;
            te_clear(&ui->modal_te);
            request_redraw(ui);
            return;
        }
        double bx_min = ui->is_archive_win ? 100.0 : ui->sidebar_w + 10.0;
        if (x > bx_min) {
            if (ui->hover_crumb >= 0) {
                Crumb crumbs[16];
                int nc = build_crumbs(ui, NULL, t, crumbs, 16);
                if (ui->hover_crumb < nc - 1) navigate_tab(ui, t, crumbs[ui->hover_crumb].full_path, true);
            } else if (!ui->is_archive_win) {
                ui->editing_path = true;
                te_set(&ui->path_te, t->dl.path);
                te_select_all(&ui->path_te);
                request_redraw(ui);
            }
        }
        return;
    }

    /* Tab bar clicks */
    if (!ui->is_chooser && !ui->is_archive_win && ui->tab_count >= 2 && y >= HEADER_H && y < top) {
        if (button == BTN_LEFT) {
            if (ui->hover_tab_add) { open_new_tab(ui, t->dl.path); return; }
            if (ui->hover_tab >= 0) {
                if (ui->hover_tab_close) close_tab(ui, ui->hover_tab);
                else {
                    ui->active_tab = ui->hover_tab;
                    sync_watcher(ui);
                    update_win_title(ui);
                    request_redraw(ui);
                }
            }
        } else if (button == BTN_MIDDLE && ui->hover_tab >= 0) {
            close_tab(ui, ui->hover_tab);
        }
        return;
    }

    if (!ui->is_archive_win && button == BTN_LEFT && ui->hover_split) {
        ui->resizing_sidebar = true;
        return;
    }

    /* Sidebar clicks */
    if (!ui->is_archive_win && x < ui->sidebar_w && y >= top && y < bot) {
        if (ui->hover_place >= 0) {
            PlaceItem *pl = &ui->places.items[ui->hover_place];
            if (button == BTN_LEFT) navigate_tab(ui, t, pl->path, true);
            else if (button == BTN_MIDDLE) open_new_tab(ui, pl->path);
            else if (button == BTN_RIGHT) open_context_menu(ui, x, y, -1, ui->hover_place);
            return;
        }
        if (ui->hover_dev >= 0 && button == BTN_LEFT) {
            click_device_row(ui, ui->hover_dev, ui->hover_dev_eject);
            return;
        }
        return;
    }

    /* Archive action strip clicks */
    if (has_arc_bar(ui) && button == BTN_LEFT && x >= vp_x(ui) && y >= top && y < top + ARCBAR_H) {
        for (int i = 0; i < 4; i++) {
            if (ui->arc_btns[i].visible &&
                x >= ui->arc_btns[i].x && x <= ui->arc_btns[i].x + ui->arc_btns[i].w &&
                y >= ui->arc_btns[i].y && y <= ui->arc_btns[i].y + ui->arc_btns[i].h) {
                int id = ui->arc_btns[i].id;
                if (id == 1) {
                    if (count_selected(t) > 0) exec_ctx_action(ui, CTX_ACT_ARC_EXTRACT_SEL);
                    else exec_ctx_action(ui, CTX_ACT_ARC_EXTRACT_ALL);
                } else if (id == 2) {
                    arc_start_picker(ui, count_selected(t) > 0 ? 3 : 2);
                } else if (id == 3) {
                    arc_start_picker(ui, 1);
                } else if (id == 4) {
                    do_request_delete_perm(ui);
                }
                return;
            }
        }
        return;
    }

    /* List column header click to sort */
    double col_top = top + (has_arc_bar(ui) ? ARCBAR_H : 0.0);
    if (ui->list_mode && button == BTN_LEFT && x >= vp_x(ui) && y >= col_top && y < vp_y(ui)) {
        double mod_w = 132.0, sz_w = 104.0;
        double sz_x = (double)ui->win_w - 18.0 - mod_w - sz_w;
        double mod_x = (double)ui->win_w - 18.0 - mod_w;
        SortMode sm = SORT_NAME;
        if (x >= mod_x) sm = SORT_MODIFIED;
        else if (x >= sz_x) sm = SORT_SIZE;
        if (t->dl.sort_mode == sm) t->dl.sort_asc = !t->dl.sort_asc;
        else { t->dl.sort_mode = sm; t->dl.sort_asc = (sm == SORT_NAME); }
        sync_view_prefs_to_tabs(ui);
        request_redraw(ui);
        return;
    }

    /* Draggable right-edge viewport scrollbar */
    if (button == BTN_LEFT && x >= (double)ui->win_w - 12.0 && y >= vp_y(ui) && y < bot) {
        double vy = vp_y(ui), vh = vp_h(ui), tot = content_total_h(ui, t);
        if (tot > vh + 1.0) {
            double thumb_h = fmax(28.0, (vh / tot) * (vh - 12.0));
            double frac = t->scroll_y / (tot - vh);
            double ty = vy + 6.0 + frac * (vh - 12.0 - thumb_h);
            ui->dragging_sb = true;
            if (y >= ty && y <= ty + thumb_h) {
                ui->sb_drag_offset = y - ty;
            } else {
                ui->sb_drag_offset = thumb_h * 0.5;
                double nf = (y - (vy + 6.0) - ui->sb_drag_offset) / (vh - 12.0 - thumb_h);
                if (nf < 0.0) nf = 0.0;
                if (nf > 1.0) nf = 1.0;
                t->scroll_y = t->target_scroll_y = nf * (tot - vh);
                request_redraw(ui);
            }
            return;
        }
    }

    /* Viewport click */
    if (x >= vp_x(ui) && y >= vp_y(ui) && y < bot) {
        ui->typeahead[0] = '\0';
        int hit = hit_test_item(ui, t, x, y);
        if (button == BTN_MIDDLE && hit >= 0) {
            FileEntry *e = &t->dl.all[t->dl.vis[hit]];
            if (e->is_dir && !e->is_trash_entry && !t->arc && !ui->is_archive_win) open_new_tab(ui, e->full_path);
            return;
        }
        if (button == BTN_RIGHT) {
            if (hit >= 0) {
                FileEntry *e = &t->dl.all[t->dl.vis[hit]];
                if (!e->selected) { clear_selection(t); e->selected = true; }
                t->focus_idx = hit;
            } else {
                clear_selection(t);
                t->focus_idx = -1;
            }
            open_context_menu(ui, x, y, hit, -1);
            return;
        }
        if (button == BTN_LEFT) {
            if (hit >= 0) {
                FileEntry *e = &t->dl.all[t->dl.vis[hit]];
                if ((is_dblclick || (ui->pref_single_click && !ui->is_chooser)) && !ctrl && !shift) {
                    clear_selection(t);
                    e->selected = true;
                    t->focus_idx = hit;
                    t->anchor_idx = hit;
                    activate_entry(ui, hit);
                    return;
                }
                bool allow_multi = (!ui->is_chooser || ui->chooser.mode == CHOOSER_OPEN_MULTI);
                if (allow_multi && shift && t->anchor_idx >= 0) {
                    if (!ctrl) clear_selection(t);
                    int lo = t->anchor_idx < hit ? t->anchor_idx : hit;
                    int hi = t->anchor_idx > hit ? t->anchor_idx : hit;
                    for (int k = lo; k <= hi && (size_t)k < t->dl.vis_count; k++) {
                        t->dl.all[t->dl.vis[k]].selected = true;
                    }
                    t->focus_idx = hit;
                } else if (allow_multi && ctrl) {
                    e->selected = !e->selected;
                    t->focus_idx = hit;
                    t->anchor_idx = hit;
                } else {
                    if (!e->selected || !allow_multi) {
                        clear_selection(t);
                        e->selected = true;
                    }
                    t->focus_idx = hit;
                    t->anchor_idx = hit;
                }
                if (ui->is_chooser && ui->chooser.mode == CHOOSER_SAVE && !e->is_dir) {
                    te_set(&ui->save_te, e->name);
                }
                ui->mouse_down_vp = true;
                ui->down_x = x;
                ui->down_y = y;
                ui->down_item = hit;
                ui->dnd_started = false;
            } else {
                if (!ctrl && !shift) clear_selection(t);
                t->focus_idx = -1;
                ui->mouse_down_vp = true;
                ui->down_x = x;
                ui->down_y = y;
                ui->down_item = -1;
                ui->dnd_started = false;
            }
            request_redraw(ui);
        }
    }
}

/* ---------- Autocomplete & Keyboard ---------- */

static void autocomplete_path(TextEdit *te) {
    char dir[PATH_MAX], pfx[NAME_MAX + 1];
    char *sl = strrchr(te->buf, '/');
    if (!sl) return;
    if (sl == te->buf) snprintf(dir, sizeof(dir), "/");
    else {
        size_t dl = (size_t)(sl - te->buf);
        if (dl >= sizeof(dir)) dl = sizeof(dir) - 1;
        memcpy(dir, te->buf, dl);
        dir[dl] = '\0';
    }
    snprintf(pfx, sizeof(pfx), "%.255s", sl + 1);
    size_t pl = strlen(pfx);

    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.' && pfx[0] != '.') continue;
        if (strncmp(de->d_name, pfx, pl) == 0) {
            char cand[PATH_MAX];
            if (strcmp(dir, "/") == 0) snprintf(cand, sizeof(cand), "/%s", de->d_name);
            else snprintf(cand, sizeof(cand), "%.3800s/%s", dir, de->d_name);
            struct stat st;
            if (stat(cand, &st) == 0 && S_ISDIR(st.st_mode)) {
                te_set(te, cand);
                break;
            }
        }
    }
    closedir(d);
}

static void typeahead_jump(AppUI *ui) {
    Tab *t = cur_tab(ui);
    int cnt = (int)t->dl.vis_count;
    size_t qlen = strlen(ui->typeahead);
    int found = -1;
    if (qlen > 0 && cnt > 0) {
        for (int i = 0; i < cnt; i++) {
            FileEntry *e = &t->dl.all[t->dl.vis[i]];
            if (strncasecmp(e->name, ui->typeahead, qlen) == 0) { found = i; break; }
        }
        if (found < 0) {
            for (int i = 0; i < cnt; i++) {
                FileEntry *e = &t->dl.all[t->dl.vis[i]];
                if (strcasestr(e->name, ui->typeahead) != NULL) { found = i; break; }
            }
        }
    }
    ui->typeahead_matched = (found >= 0);
    if (found >= 0) {
        clear_selection(t);
        t->dl.all[t->dl.vis[found]].selected = true;
        t->focus_idx = found;
        t->anchor_idx = found;
        ensure_idx_visible(ui, t, found);
    }
    request_redraw(ui);
}

static void on_key(WlWin *w, xkb_keysym_t sym, const char *utf8,
                   bool ctrl, bool shift, bool alt, void *ud) {
    AppUI *ui = ud;
    Tab *t = cur_tab(ui);

    if (ui->overlay == OVERLAY_APP_CHOOSER) {
        int total = ui->app_rec_count + ui->app_all_count;
        if (sym == XKB_KEY_Escape) {
            ui->overlay = ui->app_launch_after ? OVERLAY_NONE : OVERLAY_PROPS;
        } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            commit_app_chooser(ui);
            return;
        } else if (sym == XKB_KEY_Down || sym == XKB_KEY_Up) {
            if (sym == XKB_KEY_Down && ui->app_sel_idx + 1 < total) ui->app_sel_idx++;
            else if (sym == XKB_KEY_Up && ui->app_sel_idx > 0) ui->app_sel_idx--;
            /* Keep highlighted row visible in the scrollable list */
            double row_y = 4.0;
            if (ui->app_rec_count > 0) {
                row_y += 22.0;
                if (ui->app_sel_idx < ui->app_rec_count) row_y += (double)ui->app_sel_idx * 30.0;
                else row_y += (double)ui->app_rec_count * 30.0 + 34.0 + (double)(ui->app_sel_idx - ui->app_rec_count) * 30.0;
            } else {
                row_y += (double)ui->app_sel_idx * 30.0;
            }
            double list_h = (ui->ov_h > 200.0) ? (ui->ov_h - 168.0) : 268.0;
            if (row_y < ui->app_scroll_y) ui->app_scroll_y = fmax(0.0, row_y - 4.0);
            else if (row_y + 30.0 > ui->app_scroll_y + list_h) ui->app_scroll_y = (row_y + 30.0) - list_h + 4.0;
        } else if (te_handle_key(&ui->app_search_te, w, sym, utf8, ctrl, shift, alt)) {
            app_chooser_rebuild(ui);
        }
        request_redraw(ui);
        return;
    }

    if (ui->overlay == OVERLAY_NEW_FOLDER || ui->overlay == OVERLAY_NEW_FILE ||
        ui->overlay == OVERLAY_LUKS_PASS || ui->overlay == OVERLAY_ARC_PASS) {
        if (sym == XKB_KEY_Escape) {
            te_clear(&ui->modal_te);
            ui->overlay = OVERLAY_NONE;
        } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            handle_overlay_click(ui, ui->ov_x + ui->ov_w - 50, ui->ov_y + 109, BTN_LEFT);
            return;
        } else {
            te_handle_key(&ui->modal_te, w, sym, utf8, ctrl, shift, alt);
        }
        request_redraw(ui);
        return;
    }

    if (ui->overlay == OVERLAY_CONFIRM_DELETE || ui->overlay == OVERLAY_CONFIRM_EMPTY_TRASH ||
        ui->overlay == OVERLAY_CONFIRM_CLOSE || ui->overlay == OVERLAY_CONFIRM_OVERWRITE) {
        if (sym == XKB_KEY_Escape) { ui->overlay = OVERLAY_NONE; request_redraw(ui); }
        else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            handle_overlay_click(ui, ui->ov_x + ui->ov_w - 50, ui->ov_y + 88, BTN_LEFT);
        }
        return;
    }

    if (ui->overlay != OVERLAY_NONE) {
        if (sym == XKB_KEY_Escape) {
            if (ui->overlay == OVERLAY_CONFLICT) ops_resolve_conflict(ui->ops, CONFLICT_CANCEL, false);
            if (ui->overlay == OVERLAY_PROPS) {
                ops_dir_stats_cancel(ui->ops);
                ui->props.scanning = false;
            }
            ui->overlay = OVERLAY_NONE;
            if (ui->win) wl_win_set_cursor(ui->win, CURSOR_DEFAULT);
            request_redraw(ui);
        }
        return;
    }

    if (ui->renaming) {
        if (sym == XKB_KEY_Escape) ui->renaming = false;
        else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) commit_inline_rename(ui);
        else te_handle_key(&ui->rename_te, w, sym, utf8, ctrl, shift, alt);
        request_redraw(ui);
        return;
    }

    if (ui->editing_path) {
        if (sym == XKB_KEY_Escape) ui->editing_path = false;
        else if (sym == XKB_KEY_Tab) autocomplete_path(&ui->path_te);
        else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            char dst[PATH_MAX];
            if (ui->path_te.buf[0] == '~') {
                const char *home = getenv("HOME");
                snprintf(dst, sizeof(dst), "%.2000s%.2000s", home ? home : "/", ui->path_te.buf + 1);
            } else {
                snprintf(dst, sizeof(dst), "%.4095s", ui->path_te.buf);
            }
            ui->editing_path = false;
            navigate_tab(ui, t, dst, true);
            return;
        } else te_handle_key(&ui->path_te, w, sym, utf8, ctrl, shift, alt);
        request_redraw(ui);
        return;
    }

    if (ui->is_chooser && ui->chooser.mode == CHOOSER_SAVE && ui->save_te_focused) {
        if (sym == XKB_KEY_Escape) { wl_win_close(w); return; }
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { chooser_try_accept(ui); return; }
        if (sym == XKB_KEY_Tab) { ui->save_te_focused = false; request_redraw(ui); return; }
        if (te_handle_key(&ui->save_te, w, sym, utf8, ctrl, shift, alt)) {
            request_redraw(ui);
            return;
        }
    }

    if (ui->filter_active) {
        if (sym == XKB_KEY_Escape) {
            ui->filter_active = false;
            te_clear(&ui->filter_te);
            t->dl.filter[0] = '\0';
            if (t->dl.is_search) reload_current_tab(ui);
            else rebuild_tab_view(ui, t);
            request_redraw(ui);
            return;
        }
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            if (ui->filter_recursive && ui->filter_te.buf[0] && !t->arc) {
                fs_run_recursive_search(&t->dl, t->dl.path, ui->filter_te.buf, ui->mime);
                rebuild_tab_view(ui, t);
                t->focus_idx = (t->dl.vis_count > 0) ? 0 : -1;
                t->scroll_y = t->target_scroll_y = 0.0;
                update_win_title(ui);
            } else if (t->dl.vis_count > 0) {
                activate_entry(ui, t->focus_idx >= 0 ? t->focus_idx : 0);
            }
            request_redraw(ui);
            return;
        }
        if (te_handle_key(&ui->filter_te, w, sym, utf8, ctrl, shift, alt)) {
            if (!ui->filter_recursive) {
                snprintf(t->dl.filter, sizeof(t->dl.filter), "%.255s", ui->filter_te.buf);
                rebuild_tab_view(ui, t);
                t->focus_idx = (t->dl.vis_count > 0) ? 0 : -1;
                t->scroll_y = t->target_scroll_y = 0.0;
            }
            request_redraw(ui);
            return;
        }
    }

    /* Consistent Esc cascade: clear type-ahead -> clear selection -> close chooser */
    if (sym == XKB_KEY_Escape) {
        if (ui->typeahead[0]) {
            ui->typeahead[0] = '\0';
            request_redraw(ui);
            return;
        }
        if (!ui->is_chooser) {
            if (count_selected(t) > 0) {
                clear_selection(t);
                request_redraw(ui);
            }
            return;
        }
        wl_win_close(w);
        return;
    }

    if (alt && sym == XKB_KEY_Left)  { go_back(ui); return; }
    if (alt && sym == XKB_KEY_Right) { go_forward(ui); return; }
    if (alt && sym == XKB_KEY_Up)    { go_up(ui); return; }
    if (alt && (sym == XKB_KEY_i || sym == XKB_KEY_I || sym == XKB_KEY_Return)) { open_properties(ui); return; }

    if (ctrl) {
        switch (sym) {
        case XKB_KEY_comma:
            if (!ui->is_chooser && !ui->is_archive_win) open_settings(ui);
            return;
        case XKB_KEY_l: case XKB_KEY_L:
            if (!ui->is_archive_win) {
                ui->editing_path = true;
                te_set(&ui->path_te, t->dl.path);
                te_select_all(&ui->path_te);
                request_redraw(ui);
            }
            return;
        case XKB_KEY_h: case XKB_KEY_H:
            t->dl.show_hidden = !t->dl.show_hidden;
            sync_view_prefs_to_tabs(ui);
            clamp_scroll(ui, t);
            request_redraw(ui);
            return;
        case XKB_KEY_f: case XKB_KEY_F:
            ui->typeahead[0] = '\0';
            ui->filter_active = true;
            ui->filter_recursive = (shift && !t->arc);
            te_clear(&ui->filter_te);
            request_redraw(ui);
            return;
        case XKB_KEY_c: case XKB_KEY_C: do_copy_or_cut(ui, false); return;
        case XKB_KEY_x: case XKB_KEY_X: do_copy_or_cut(ui, true); return;
        case XKB_KEY_v: case XKB_KEY_V: do_paste(ui, NULL); return;
        case XKB_KEY_a: case XKB_KEY_A:
            if (!ui->is_chooser || ui->chooser.mode == CHOOSER_OPEN_MULTI) {
                for (size_t i = 0; i < t->dl.vis_count; i++) t->dl.all[t->dl.vis[i]].selected = true;
                request_redraw(ui);
            }
            return;
        case XKB_KEY_z: case XKB_KEY_Z:
            if (!t->arc) {
                char msg[256] = {0};
                if (ops_undo(ui->ops, msg, sizeof(msg))) {
                    reload_current_tab(ui);
                    show_toast(ui, msg, false);
                } else if (msg[0]) show_toast(ui, msg, true);
            }
            return;
        case XKB_KEY_n: case XKB_KEY_N:
            if (shift && !t->dl.is_trash && !t->arc) {
                ui->overlay = OVERLAY_NEW_FOLDER;
                te_clear(&ui->modal_te);
                request_redraw(ui);
            }
            return;
        case XKB_KEY_t: case XKB_KEY_T:
            if (!ui->is_archive_win) open_new_tab(ui, t->dl.path);
            return;
        case XKB_KEY_w: case XKB_KEY_W:
            if (ui->is_archive_win) wl_win_close(w);
            else close_tab(ui, ui->active_tab);
            return;
        case XKB_KEY_Tab: case XKB_KEY_ISO_Left_Tab:
            if (!ui->is_chooser && !ui->is_archive_win && ui->tab_count > 1) {
                ui->active_tab = (ui->active_tab + (shift ? ui->tab_count - 1 : 1)) % ui->tab_count;
                sync_watcher(ui);
                update_win_title(ui);
                request_redraw(ui);
            }
            return;
        case XKB_KEY_r: case XKB_KEY_R: reload_current_tab(ui); return;
        case XKB_KEY_1: ui->list_mode = false; clamp_scroll(ui, t); state_save(ui); request_redraw(ui); return;
        case XKB_KEY_2: ui->list_mode = true; clamp_scroll(ui, t); state_save(ui); request_redraw(ui); return;
        case XKB_KEY_plus: case XKB_KEY_equal:
            if (ui->list_mode) {
                int ns = list_step_size(ui->list_icon_sz, 1);
                if (ns != ui->list_icon_sz) {
                    ui->list_icon_sz = ns;
                    thumbs_invalidate_queue(ui->thumbs);
                    clamp_scroll(ui, t);
                    state_save(ui);
                    request_redraw(ui);
                }
            } else if (ui->grid_icon_sz < 128) {
                ui->grid_icon_sz += 16;
                thumbs_invalidate_queue(ui->thumbs);
                clamp_scroll(ui, t);
                state_save(ui);
                request_redraw(ui);
            }
            return;
        case XKB_KEY_minus:
            if (ui->list_mode) {
                int ns = list_step_size(ui->list_icon_sz, -1);
                if (ns != ui->list_icon_sz) {
                    ui->list_icon_sz = ns;
                    thumbs_invalidate_queue(ui->thumbs);
                    clamp_scroll(ui, t);
                    state_save(ui);
                    request_redraw(ui);
                }
            } else if (ui->grid_icon_sz > 64) {
                ui->grid_icon_sz -= 16;
                thumbs_invalidate_queue(ui->thumbs);
                clamp_scroll(ui, t);
                state_save(ui);
                request_redraw(ui);
            }
            return;
        default: break;
        }
        return;
    }

    if (sym == XKB_KEY_slash) {
        ui->typeahead[0] = '\0';
        ui->filter_active = true;
        ui->filter_recursive = false;
        te_clear(&ui->filter_te);
        request_redraw(ui);
        return;
    }
    if (sym == XKB_KEY_BackSpace) {
        if (ui->typeahead[0]) {
            size_t l = strlen(ui->typeahead);
            while (l > 0 && ((unsigned char)ui->typeahead[l - 1] & 0xC0) == 0x80) l--;
            if (l > 0) l--;
            ui->typeahead[l] = '\0';
            if (l > 0) {
                ui->typeahead_until_ms = mono_ms() + 1800.0;
                arm_anim(ui, 100);
                typeahead_jump(ui);
            } else {
                request_redraw(ui);
            }
            return;
        }
        go_up(ui);
        return;
    }
    if (sym == XKB_KEY_F2) { start_inline_rename(ui); return; }
    if (sym == XKB_KEY_F4) {
        if (!t->arc) mime_open_terminal(t->dl.is_trash ? getenv("HOME") : t->dl.path);
        return;
    }
    if (sym == XKB_KEY_F5) { reload_current_tab(ui); return; }
    if (sym == XKB_KEY_Delete) {
        if (shift || t->arc) do_request_delete_perm(ui);
        else do_trash_selected(ui);
        return;
    }
    if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        ui->typeahead[0] = '\0';
        if (ui->is_chooser && ui->chooser.mode == CHOOSER_OPEN_DIR && t->focus_idx < 0) chooser_try_accept(ui);
        else if (ui->is_chooser && ui->chooser.mode == CHOOSER_OPEN_MULTI && count_selected(t) > 1) chooser_try_accept(ui);
        else activate_entry(ui, t->focus_idx);
        return;
    }

    /* Arrow / Grid / List keyboard navigation */
    int cnt = (int)t->dl.vis_count;
    if (cnt == 0) return;
    int cols = ui->list_mode ? 1 : grid_metrics(ui).cols;
    int nf = t->focus_idx < 0 ? 0 : t->focus_idx;
    bool moved = false;

    if (sym == XKB_KEY_Left)  { nf = nf > 0 ? nf - 1 : 0; moved = true; }
    else if (sym == XKB_KEY_Right) { nf = nf + 1 < cnt ? nf + 1 : cnt - 1; moved = true; }
    else if (sym == XKB_KEY_Up)    { nf = nf >= cols ? nf - cols : 0; moved = true; }
    else if (sym == XKB_KEY_Down)  { nf = nf + cols < cnt ? nf + cols : cnt - 1; moved = true; }
    else if (sym == XKB_KEY_Home)  { nf = 0; moved = true; }
    else if (sym == XKB_KEY_End)   { nf = cnt - 1; moved = true; }
    else if (sym == XKB_KEY_Page_Up)   { nf = nf >= cols * 4 ? nf - cols * 4 : 0; moved = true; }
    else if (sym == XKB_KEY_Page_Down) { nf = nf + cols * 4 < cnt ? nf + cols * 4 : cnt - 1; moved = true; }

    if (moved) {
        ui->typeahead[0] = '\0';
        bool allow_multi = (!ui->is_chooser || ui->chooser.mode == CHOOSER_OPEN_MULTI);
        if (allow_multi && shift && t->anchor_idx >= 0) {
            clear_selection(t);
            int lo = t->anchor_idx < nf ? t->anchor_idx : nf;
            int hi = t->anchor_idx > nf ? t->anchor_idx : nf;
            for (int k = lo; k <= hi; k++) t->dl.all[t->dl.vis[k]].selected = true;
        } else {
            clear_selection(t);
            t->dl.all[t->dl.vis[nf]].selected = true;
            t->anchor_idx = nf;
        }
        t->focus_idx = nf;
        if (ui->is_chooser && ui->chooser.mode == CHOOSER_SAVE && !t->dl.all[t->dl.vis[nf]].is_dir) {
            te_set(&ui->save_te, t->dl.all[t->dl.vis[nf]].name);
        }
        ensure_idx_visible(ui, t, nf);
        request_redraw(ui);
        return;
    }

    /* Visible Dolphin-style type-ahead jump (1.8 s window, Esc clears, BackSpace edits) */
    if (!alt && utf8 && (unsigned char)utf8[0] >= 0x20 && (unsigned char)utf8[0] != 0x7f) {
        double now = mono_ms();
        if (now > ui->typeahead_until_ms) ui->typeahead[0] = '\0';
        size_t tl = strlen(ui->typeahead), ul = strlen(utf8);
        if (tl + ul + 1 < sizeof(ui->typeahead)) {
            memcpy(ui->typeahead + tl, utf8, ul + 1);
        }
        ui->typeahead_until_ms = now + 1800.0;
        arm_anim(ui, 100);
        typeahead_jump(ui);
    }
}

static void on_dnd_hover(WlWin *w, double x, double y, bool active, void *ud) {
    (void)w;
    AppUI *ui = ud;
    ui->dnd_hovering = active;
    ui->dnd_hx = x;
    ui->dnd_hy = y;
    request_redraw(ui);
}

static void on_drop_uris(WlWin *w, double x, double y, char **paths, int count,
                         bool move_action, void *ud) {
    (void)w;
    AppUI *ui = ud;
    Tab *t = cur_tab(ui);
    if (count <= 0) return;

    if (t->arc) {
        if (!arc_is_writable(t->arc)) {
            show_toast(ui, "Archive format is read-only", true);
            return;
        }
        if (!ops_start_arc(ui->ops, OP_ARC_ADD, arc_path(t->arc), t->arc_subpath, t->arc_pass, paths, count, NULL)) {
            show_toast(ui, "Another file operation is in progress", true);
        }
        return;
    }

    double top = body_top_y(ui);
    if (!ui->is_archive_win && x < ui->sidebar_w && y >= top) {
        double sy = top + 34.0 - ui->sidebar_scroll_y;
        for (int i = 0; i < ui->places.count; i++) {
            if (y >= sy && y < sy + 28.0) {
                PlaceItem *pl = &ui->places.items[i];
                if (pl->is_trash) ops_start(ui->ops, OP_TRASH, paths, count, NULL);
                else ops_start(ui->ops, move_action ? OP_MOVE : OP_COPY, paths, count, pl->path);
                return;
            }
            sy += 30.0;
        }
        /* Dropped below Places items -> pin folder bookmark */
        struct stat st;
        if (count == 1 && stat(paths[0], &st) == 0 && S_ISDIR(st.st_mode)) {
            if (places_add_bookmark(&ui->places, paths[0])) {
                show_toast(ui, "Pinned to Places", false);
                request_redraw(ui);
            }
        }
        return;
    }

    if (!t->dl.is_trash) {
        int hit = hit_test_item(ui, t, x, y);
        const char *dst = t->dl.path;
        if (hit >= 0 && t->dl.all[t->dl.vis[hit]].is_dir) {
            dst = t->dl.all[t->dl.vis[hit]].full_path;
        }
        ops_start(ui->ops, move_action ? OP_MOVE : OP_COPY, paths, count, dst);
    }
}

static bool on_close_request(WlWin *w, void *ud) {
    (void)w;
    AppUI *ui = ud;
    if (ui->op_prog.active) {
        ui->overlay = OVERLAY_CONFIRM_CLOSE;
        request_redraw(ui);
        return false;
    }
    state_save(ui);
    return true;
}

/* ---------- Lifecycle & Event Loop Hooks ---------- */

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void decode_file_uri_or_path(const char *in, char *out, size_t out_sz) {
    if (!in) { out[0] = '\0'; return; }
    if (strncmp(in, "file://", 7) != 0) {
        snprintf(out, out_sz, "%.4095s", in);
        return;
    }
    const char *p = in + 7;
    if (strncmp(p, "localhost/", 10) == 0) p += 9;
    size_t j = 0;
    while (*p && j + 1 < out_sz) {
        if (*p == '%' && p[1] && p[2]) {
            int h1 = hex_val(p[1]), h2 = hex_val(p[2]);
            if (h1 >= 0 && h2 >= 0) {
                out[j++] = (char)((h1 << 4) | h2);
                p += 3;
                continue;
            }
        }
        out[j++] = *p++;
    }
    out[j] = '\0';
}

static AppUI *ui_create_internal(const char *start_dir, const ChooserConfig *chooser, bool force_archive) {
    AppUI *ui = calloc(1, sizeof(*ui));
    if (!ui) return NULL;
    if (!renderer_init(&ui->r)) { free(ui); return NULL; }

    ui->icons = icons_create();
    ui->mime = mime_create();
    ui->ops = ops_create();
    ui->thumbs = thumbs_create();
    ui->udisks = udisks_create(on_udisks_changed, ui);
    fs_watch_init(&ui->watcher);
    places_load(&ui->places);

    ui->anim_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    ui->picker_fd = -1;
    ui->picker_pid = -1;
    ui->win_w = 1040;
    ui->win_h = 680;
    ui->scale = 1.0;
    ui->sidebar_w = 196.0;
    ui->grid_icon_sz = 80;
    ui->list_icon_sz = 18;
    ui->hover_item = -1;
    ui->hover_place = -1;
    ui->hover_dev = -1;
    ui->hover_crumb = -1;
    ui->hover_tab = -1;

    /* Default preferences */
    ui->pref_startup_last = true;
    ui->pref_single_click = false;
    ui->pref_arc_browse = true;
    ui->pref_confirm_delete = true;

    SortMode sm = SORT_NAME;
    bool asc = true, df = true, hid = false;
    state_load(ui, &sm, &asc, &df, &hid);

    if (chooser && chooser->mode != CHOOSER_NONE) {
        ui->chooser = *chooser;
        ui->is_chooser = true;
        ui->win_w = 920;
        ui->win_h = 600;
        if (chooser->mode == CHOOSER_SAVE) {
            te_set(&ui->save_te, chooser->init_name[0] ? chooser->init_name : "untitled");
            te_select_stem(&ui->save_te, false);
            ui->save_te_focused = true;
        }
    }

    ui->tab_count = 1;
    ui->active_tab = 0;
    dirlist_init(&ui->tabs[0].dl);
    ui->tabs[0].dl.sort_mode = sm;
    ui->tabs[0].dl.sort_asc = asc;
    ui->tabs[0].dl.dirs_first = df;
    ui->tabs[0].dl.show_hidden = hid;

    char decoded[PATH_MAX] = {0};
    if (start_dir && *start_dir) decode_file_uri_or_path(start_dir, decoded, sizeof(decoded));

    if (!ui->is_chooser && decoded[0]) {
        struct stat st;
        if (stat(decoded, &st) == 0 && !S_ISDIR(st.st_mode)) {
            if (force_archive || arc_is_archive_path(decoded, NULL)) {
                ui->is_archive_win = true;
                ui->list_mode = true; /* Archives default to crisp details list like Ark */
                ui->win_w = 880;
                ui->win_h = 560;
                open_archive_in_tab(ui, &ui->tabs[0], decoded, "", "", true);
                return ui;
            }
            /* Regular file passed on CLI (e.g. FileManager1.ShowItems): open parent & highlight file */
            char parent[PATH_MAX], base[NAME_MAX + 1] = {0};
            snprintf(parent, sizeof(parent), "%s", decoded);
            char *sl = strrchr(parent, '/');
            if (sl) {
                snprintf(base, sizeof(base), "%.255s", sl + 1);
                if (sl == parent) parent[1] = '\0';
                else *sl = '\0';
            } else {
                snprintf(parent, sizeof(parent), "/");
            }
            navigate_tab(ui, &ui->tabs[0], parent, true);
            select_name_in_tab(ui, &ui->tabs[0], base);
            return ui;
        }
    }

    const char *dir = decoded[0] ? decoded : NULL;
    if (!dir && ui->is_chooser && ui->chooser_last_dir[0]) {
        struct stat st;
        if (stat(ui->chooser_last_dir, &st) == 0 && S_ISDIR(st.st_mode)) dir = ui->chooser_last_dir;
    }
    if (!dir && !ui->is_chooser && ui->pref_startup_last && ui->last_dir[0]) {
        struct stat st;
        if (stat(ui->last_dir, &st) == 0 && S_ISDIR(st.st_mode)) dir = ui->last_dir;
    }
    if (!dir) dir = getenv("HOME");
    if (!dir) dir = "/";
    navigate_tab(ui, &ui->tabs[0], dir, true);
    return ui;
}

AppUI *ui_create_ex(const char *start_dir, const ChooserConfig *chooser) {
    return ui_create_internal(start_dir, chooser, false);
}

AppUI *ui_create_archive(const char *archive_path) {
    return ui_create_internal(archive_path, NULL, true);
}

AppUI *ui_create(const char *start_dir) {
    return ui_create_internal(start_dir, NULL, false);
}

bool ui_is_archive_window(const AppUI *ui) {
    return ui && ui->is_archive_win;
}

void ui_destroy(AppUI *ui) {
    if (!ui) return;
    picker_close(ui);
    free_paths(ui->cut_paths, ui->cut_count);
    free_paths(ui->chooser_res, ui->chooser_res_count);
    for (int i = 0; i < ui->tab_count; i++) {
        tab_close_arc(&ui->tabs[i]);
        dirlist_free(&ui->tabs[i].dl);
    }
    if (ui->anim_fd >= 0) close(ui->anim_fd);
    fs_watch_destroy(&ui->watcher);
    udisks_destroy(ui->udisks);
    thumbs_destroy(ui->thumbs);
    ops_destroy(ui->ops);
    mime_destroy(ui->mime);
    icons_destroy(ui->icons);
    renderer_destroy(&ui->r);
    free(ui);
}

void ui_attach_window(AppUI *ui, WlWin *win) {
    ui->win = win;
    update_win_title(ui);
}

void ui_open_properties(AppUI *ui) {
    if (ui) open_properties(ui);
}

int ui_get_chooser_results(const AppUI *ui, char ***paths_out) {
    if (!ui || ui->chooser_res_count <= 0) { *paths_out = NULL; return 0; }
    char **copy = calloc((size_t)ui->chooser_res_count, sizeof(char *));
    for (int i = 0; i < ui->chooser_res_count; i++) copy[i] = strdup(ui->chooser_res[i]);
    *paths_out = copy;
    return ui->chooser_res_count;
}

int ui_get_inotify_fd(const AppUI *ui) { return ui ? ui->watcher.inotify_fd : -1; }
int ui_get_udisks_fd(const AppUI *ui)  { return ui ? udisks_get_fd(ui->udisks) : -1; }
int ui_get_ops_fd(const AppUI *ui)     { return ui ? ops_get_eventfd(ui->ops) : -1; }
int ui_get_thumbs_fd(const AppUI *ui)  { return ui ? thumbs_get_eventfd(ui->thumbs) : -1; }
int ui_get_anim_fd(const AppUI *ui)    { return ui ? ui->anim_fd : -1; }
int ui_get_picker_fd(const AppUI *ui)  { return ui ? ui->picker_fd : -1; }

void ui_on_picker(AppUI *ui) {
    if (!ui || ui->picker_fd < 0) return;
    bool eof = false;
    for (;;) {
        if (ui->picker_len + 1024 >= ui->picker_cap) {
            size_t nc = ui->picker_cap ? ui->picker_cap * 2 : 2048;
            char *nb = realloc(ui->picker_buf, nc);
            if (!nb) { eof = true; break; }
            ui->picker_buf = nb;
            ui->picker_cap = nc;
        }
        ssize_t n = read(ui->picker_fd, ui->picker_buf + ui->picker_len, ui->picker_cap - ui->picker_len - 1);
        if (n > 0) {
            ui->picker_len += (size_t)n;
            ui->picker_buf[ui->picker_len] = '\0';
        } else if (n == 0) {
            eof = true;
            break;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
        } else {
            eof = true;
            break;
        }
    }
    if (!eof) return;

    /* Parse NUL-separated paths from child chooser */
    int cap = 16, cnt = 0;
    char **paths = NULL;
    if (ui->picker_len > 0) {
        paths = malloc((size_t)cap * sizeof(char *));
        size_t pos = 0;
        while (pos < ui->picker_len) {
            const char *s = ui->picker_buf + pos;
            size_t l = strnlen(s, ui->picker_len - pos);
            if (l > 0 && s[0] == '/') {
                if (cnt == cap) {
                    cap *= 2;
                    char **np = realloc(paths, (size_t)cap * sizeof(char *));
                    if (!np) break;
                    paths = np;
                }
                paths[cnt++] = strndup(s, l);
            }
            pos += l + 1;
        }
    }

    int mode = ui->picker_mode;
    char ap[PATH_MAX], sub[PATH_MAX], pass[256];
    snprintf(ap, sizeof(ap), "%s", ui->picker_arc_path);
    snprintf(sub, sizeof(sub), "%s", ui->picker_arc_sub);
    snprintf(pass, sizeof(pass), "%s", ui->picker_arc_pass);
    char **sel_mem = ui->picker_sel_members;
    int sel_cnt = ui->picker_sel_count;
    ui->picker_sel_members = NULL;
    ui->picker_sel_count = 0;
    picker_close(ui);

    if (cnt > 0) {
        if (mode == 1) {
            if (!ops_start_arc(ui->ops, OP_ARC_ADD, ap, sub, pass, paths, cnt, NULL))
                show_toast(ui, "Another file operation is in progress", true);
        } else if (mode == 2) {
            char *p[1] = { ap };
            if (!ops_start(ui->ops, OP_EXTRACT, p, 1, paths[0]))
                show_toast(ui, "Another file operation is in progress", true);
        } else if (mode == 3 && sel_cnt > 0) {
            if (!ops_start_arc(ui->ops, OP_ARC_EXTRACT_SEL, ap, sub, pass, sel_mem, sel_cnt, paths[0]))
                show_toast(ui, "Another file operation is in progress", true);
        }
    }
    free_paths(paths, cnt);
    free_paths(sel_mem, sel_cnt);
    request_redraw(ui);
}

void ui_on_inotify(AppUI *ui) {
    if (fs_watch_drain(&ui->watcher)) {
        ui->inotify_due_ms = mono_ms() + 35.0;
        arm_anim(ui, 20);
    }
}

void ui_on_udisks(AppUI *ui) { udisks_process(ui->udisks); }

void ui_on_ops(AppUI *ui) {
    ops_drain_eventfd(ui->ops);
    if (ui->overlay == OVERLAY_PROPS && ui->props.scanning) {
        DirStatsProgress dsp;
        if (ops_dir_stats_get(ui->ops, &dsp)) {
            ui->props.bytes = ui->props.base_bytes + dsp.bytes;
            ui->props.disk_bytes = ui->props.base_disk_bytes + dsp.disk_bytes;
            ui->props.sub_files = dsp.files;
            ui->props.sub_dirs = dsp.dirs;
            if (dsp.finished || !dsp.running) ui->props.scanning = false;
        }
    }
    ops_get_progress(ui->ops, &ui->op_prog);
    if (ui->op_prog.waiting_conflict && ui->overlay != OVERLAY_CONFLICT) {
        ui->conflict_apply_all = false;
        ui->overlay = OVERLAY_CONFLICT;
    } else if (!ui->op_prog.waiting_conflict && ui->overlay == OVERLAY_CONFLICT) {
        ui->overlay = OVERLAY_NONE;
    }
    if (ui->op_prog.finished) {
        if (ui->op_prog.status_msg[0]) show_toast(ui, ui->op_prog.status_msg, ui->op_prog.had_error);
        else if (ui->op_prog.kind == OP_EXTRACT || ui->op_prog.kind == OP_ARC_EXTRACT_SEL)
            show_toast(ui, "Extracted successfully", false);
        ops_clear_finished(ui->ops);
        ops_get_progress(ui->ops, &ui->op_prog);
        reload_current_tab(ui);
    }
    request_redraw(ui);
}

void ui_on_thumbs(AppUI *ui) {
    thumbs_drain_eventfd(ui->thumbs);
    if (thumbs_harvest(ui->thumbs)) request_redraw(ui);
}

void ui_on_anim_tick(AppUI *ui) {
    uint64_t exp;
    while (read(ui->anim_fd, &exp, sizeof(exp)) > 0) {}

    bool keep = false;
    double now = mono_ms();

    if (ui->inotify_due_ms > 0.0) {
        if (now >= ui->inotify_due_ms) {
            ui->inotify_due_ms = 0.0;
            reload_current_tab(ui);
        } else keep = true;
    }

    if (ui->typeahead[0]) {
        if (now >= ui->typeahead_until_ms) {
            ui->typeahead[0] = '\0';
            request_redraw(ui);
        } else keep = true;
    }

    if (ui->toast_msg[0]) {
        if (now >= ui->toast_until_ms) {
            ui->toast_msg[0] = '\0';
            request_redraw(ui);
        } else keep = true;
    }

    if (!keep) disarm_anim(ui);
}

WlWinCallbacks ui_window_callbacks(void) {
    WlWinCallbacks cb = {
        .on_draw = on_draw,
        .on_frame = on_frame,
        .on_resize = on_resize,
        .on_button = on_button,
        .on_motion = on_motion,
        .on_leave = on_leave,
        .on_scroll = on_scroll,
        .on_key = on_key,
        .on_drop_uris = on_drop_uris,
        .on_dnd_hover = on_dnd_hover,
        .on_close = on_close_request,
    };
    return cb;
}

bool ui_render_offscreen_png(AppUI *ui, int lw, int lh, double scale,
                             const char *mode_str, const char *out_png) {
    Tab *t = cur_tab(ui);
    ui->win_w = lw;
    ui->win_h = lh;
    ui->scale = scale;

    if (strcmp(mode_str, "hidden") == 0) {
        ui->list_mode = false;
        t->dl.show_hidden = true;
        rebuild_tab_view(ui, t);
    } else if (strcmp(mode_str, "list-large") == 0) {
        ui->list_mode = true;
        ui->list_icon_sz = 32;
    } else if (strcmp(mode_str, "list") == 0 || strcmp(mode_str, "menu") == 0 ||
               strcmp(mode_str, "props") == 0 || strcmp(mode_str, "props-dir") == 0 ||
               strcmp(mode_str, "apps") == 0 || strcmp(mode_str, "apps-pdf") == 0 ||
               strcmp(mode_str, "archive") == 0 || strcmp(mode_str, "symlinks-list") == 0) {
        ui->list_mode = true;
    } else if (strcmp(mode_str, "chooser-open") == 0 || strcmp(mode_str, "settings") == 0 ||
               strcmp(mode_str, "symlinks") == 0 || strcmp(mode_str, "typeahead") == 0) {
        ui->list_mode = false;
    } else if (strcmp(mode_str, "chooser-save") == 0) {
        ui->list_mode = true;
    } else {
        ui->list_mode = false;
    }

    if (t->dl.vis_count > 0) {
        int pick = 0;
        if (strcmp(mode_str, "props") == 0 || strcmp(mode_str, "apps") == 0) {
            for (size_t i = 0; i < t->dl.vis_count; i++) {
                if (!t->dl.all[t->dl.vis[i]].is_dir) { pick = (int)i; break; }
            }
        }
        clear_selection(t);
        if (strcmp(mode_str, "props-dir") == 0) {
            t->focus_idx = -1;
        } else {
            t->focus_idx = pick;
            t->dl.all[t->dl.vis[pick]].selected = true;
        }
    }

    int pw = (int)lround((double)lw * scale);
    int ph = (int)lround((double)lh * scale);
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, scale, scale);
    render_frame(ui, cr, lw, lh, scale);

    for (int i = 0; i < 8; i++) {
        usleep(30000);
        thumbs_harvest(ui->thumbs);
    }

    if (strcmp(mode_str, "menu") == 0 && t->dl.vis_count > 0) {
        open_context_menu(ui, (double)lw * 0.42, (double)lh * 0.25, t->focus_idx, -1);
    } else if (strcmp(mode_str, "props") == 0 || strcmp(mode_str, "props-dir") == 0) {
        open_properties(ui);
        for (int i = 0; i < 40 && ui->props.scanning; i++) {
            usleep(10000);
            ui_on_ops(ui);
        }
    } else if (strcmp(mode_str, "apps") == 0 && t->dl.vis_count > 0) {
        open_app_chooser(ui, t->dl.all[t->dl.vis[t->focus_idx]].mime, true, false);
    } else if (strcmp(mode_str, "apps-pdf") == 0) {
        open_app_chooser(ui, "application/pdf", true, false);
    } else if (strcmp(mode_str, "settings") == 0) {
        open_settings(ui);
    } else if (strcmp(mode_str, "typeahead") == 0) {
        snprintf(ui->typeahead, sizeof(ui->typeahead), "doc");
        ui->typeahead_until_ms = mono_ms() + 1800.0;
        typeahead_jump(ui);
    }

    render_frame(ui, cr, lw, lh, scale);
    cairo_status_t st = cairo_surface_write_to_png(surf, out_png);
    cairo_destroy(cr);
    cairo_surface_destroy(surf);
    return st == CAIRO_STATUS_SUCCESS;
}
