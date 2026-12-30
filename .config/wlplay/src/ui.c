#define _GNU_SOURCE
#include "ui.h"
#include "qr.h"
#include "textedit.h"

#include <ctype.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#define TOPBAR_H   42.0
#define SIDEBAR_W  210.0
#define PROFILE_H  52.0
#define MAX_HITS   1024
#define MAX_HIST   32

typedef enum {
    VIEW_INSTALLED = 0,
    VIEW_RECENT,
    VIEW_ALL,
    VIEW_DOWNLOADS,
    VIEW_NONSTEAM,
    VIEW_STORE,
    VIEW_WISHLIST,
    VIEW_STORE_DETAIL,
    VIEW_FAVORITES,
    VIEW_COLLECTION,
    VIEW_DETAIL,
    VIEW_PROFILE,
} ViewKind;

typedef struct {
    ViewKind kind;
    size_t col_idx;
    uint32_t appid;
} NavTarget;

typedef enum {
    PICKER_NONE = 0,
    PICKER_SORT,
    PICKER_WL_SORT,
    PICKER_LAUNCH_MODE,
    PICKER_DETAIL_PROTON,
    PICKER_SETTINGS_PROTON,
    PICKER_MODAL_PROTON,
    PICKER_STORE_GENRE,
    PICKER_STORE_SORT,
    PICKER_STORE_PRICE,
    PICKER_GAME_COLLECTIONS,
} PickerKind;

typedef enum {
    MODAL_NONE = 0,
    MODAL_NONSTEAM,
    MODAL_NEW_COLLECTION,
    MODAL_STEAM_QR,
    MODAL_SHOT_PREVIEW,
    MODAL_GAME_PROPS,
} ModalKind;

typedef enum {
    FOCUS_NONE = 0,
    FOCUS_FILTER,
    FOCUS_STORE_SEARCH,
    FOCUS_DETAIL_ARGS,
    FOCUS_NS_NAME,
    FOCUS_NS_EXE,
    FOCUS_NS_WD,
    FOCUS_NS_ARGS,
    FOCUS_COL_NAME,
} FocusField;

typedef enum {
    HIT_NONE = 0,
    HIT_BACK,
    HIT_FORWARD,
    HIT_BREADCRUMB_PARENT,
    HIT_STATUS_PILL,
    HIT_FILTER_BOX,
    HIT_FILTER_CLEAR,
    HIT_REFRESH,
    HIT_SETTINGS_BTN,

    HIT_NAV_INSTALLED,
    HIT_NAV_RECENT,
    HIT_NAV_ALL,
    HIT_NAV_DOWNLOADS,
    HIT_NAV_NONSTEAM,
    HIT_NAV_STORE,
    HIT_NAV_WISHLIST,
    HIT_NAV_ADD_NONSTEAM,
    HIT_NAV_FAVORITES,
    HIT_NAV_NEW_COL,
    HIT_NAV_COLLECTION,
    HIT_NAV_PROFILE,

    HIT_STORE_TAB,
    HIT_STORE_CAT,
    HIT_STORE_FEAT_PREV,
    HIT_STORE_FEAT_NEXT,
    HIT_STORE_SHELF_ALL,
    HIT_STORE_GENRE_PICKER,
    HIT_STORE_SORT_PICKER,
    HIT_STORE_PRICE_PICKER,
    HIT_STORE_HIDE_OWNED,
    HIT_STORE_DETAIL_GENRE,
    HIT_STORE_SEARCH_BOX,
    HIT_STORE_SEARCH_CLEAR,
    HIT_STORE_OPEN,
    HIT_STORE_BUY_HELIUM,
    HIT_STORE_OPEN_STEAM,
    HIT_STORE_TOGGLE_WL,
    HIT_STORE_OPEN_LIB,
    HIT_STORE_SHOT,
    HIT_WL_SORT_TRIGGER,
    HIT_WL_AUTH_BTN,
    HIT_SHOT_PREV,
    HIT_SHOT_NEXT,

    HIT_SORT_TRIGGER,
    HIT_VIEW_GRID,
    HIT_VIEW_LIST,
    HIT_GAME_OPEN,
    HIT_GAME_PLAY,
    HIT_GAME_FAV,

    /* Detail view & Game Properties modal */
    HIT_DETAIL_PRIMARY,
    HIT_DETAIL_FAV,
    HIT_DETAIL_PROPS,
    HIT_DETAIL_COL_LINK,
    HIT_DETAIL_ACH_TAB,
    HIT_DETAIL_OPEN_DIR,
    HIT_DETAIL_VERIFY,
    HIT_DETAIL_EDIT_NS,
    HIT_DETAIL_STORE,
    HIT_DETAIL_UNINSTALL,
    HIT_DETAIL_MODE_PICKER,
    HIT_DETAIL_PROTON_PICKER,
    HIT_DETAIL_TOGGLE_GM,
    HIT_DETAIL_TOGGLE_MH,
    HIT_DETAIL_TOGGLE_GS,
    HIT_DETAIL_TOGGLE_AC,
    HIT_DETAIL_ARGS_BOX,
    HIT_DETAIL_OPEN_PFX,
    HIT_DETAIL_CLEAR_SHADER,
    HIT_PROPS_COL_EDIT,

    /* Downloads view */
    HIT_DL_SHUTDOWN_STEAM,
    HIT_DL_OPEN_STEAM,
    HIT_DL_UPDATE_GAME,

    /* Settings popover */
    HIT_SET_AUTO_CLOSE,
    HIT_SET_DEF_GM,
    HIT_SET_DEF_MH,
    HIT_SET_KEEP_TRAY,
    HIT_SET_DEF_PROTON,
    HIT_SET_LOW_BLOAT,
    HIT_SET_SHUTDOWN_STEAM,
    HIT_SET_STEAM_AUTH,
    HIT_SET_OPEN_STORE,
    HIT_SET_POPOVER_BODY,

    /* Picker item */
    HIT_PICKER_OPTION,

    /* Context menu item */
    HIT_CTX_PLAY,
    HIT_CTX_DETAIL,
    HIT_CTX_FAV,
    HIT_CTX_FOLDER,
    HIT_CTX_EDIT_NS,
    HIT_CTX_BODY,

    /* Modal items */
    HIT_MODAL_BODY,
    HIT_MODAL_FIELD,
    HIT_MODAL_PROTON_PICKER,
    HIT_MODAL_TOGGLE_GM,
    HIT_MODAL_TOGGLE_MH,
    HIT_MODAL_TOGGLE_GS,
    HIT_MODAL_CANCEL,
    HIT_MODAL_SAVE,
} HitKind;

typedef struct {
    HitKind kind;
    double x, y, w, h;
    uint32_t u32;
    int idx;
    WlCursorKind cursor;
} HitRect;

struct UiApp {
    SteamState *st;
    StoreClient *sc;
    Renderer *r;
    CoverCache *cc;
    WlWin *win;
    Tray *tray;

    int lw, lh;
    double scale;
    bool sync_covers; /* true during --render-shot */
    bool quit_req;

    /* Navigation */
    NavTarget cur;
    NavTarget hist[MAX_HIST];
    int hist_len;
    int hist_pos;

    /* Cached filtered & sorted game indices */
    size_t *filtered;
    size_t filtered_count;
    size_t filtered_cap;
    bool list_dirty;

    /* Scroll state */
    double main_scroll;
    double main_max_scroll;
    double sb_scroll;
    double sb_max_scroll;

    /* Detail cache */
    GameDetail detail;
    uint32_t detail_loaded_appid;
    bool uninstall_armed;
    int ach_filter; /* 0=All, 1=Unlocked, 2=Locked */

    /* Text inputs */
    FocusField focus;
    TextEdit te_filter;
    TextEdit te_store_search;
    TextEdit te_detail_args;

    /* Store & Wishlist state */
    StoreQuery store_q;
    int store_feat_page;
    int store_feat_pages;
    bool store_hide_owned;
    bool store_search_hide_owned;
    WishlistSort wl_sort;
    int preview_shot_idx;
    double last_qr_poll;

    /* Overlays */
    bool settings_open;
    PickerKind picker;
    double picker_x, picker_y, picker_w;

    bool ctx_open;
    double ctx_x, ctx_y;
    uint32_t ctx_appid;

    ModalKind modal;
    uint32_t modal_edit_appid;
    TextEdit te_ns_name;
    TextEdit te_ns_exe;
    TextEdit te_ns_wd;
    TextEdit te_ns_args;
    char modal_proton[128];
    bool modal_gm, modal_mh, modal_gs;
    TextEdit te_col_name;

    /* Pointer & hit testing */
    double ptr_x, ptr_y;
    bool ptr_inside;
    HitRect hits[MAX_HITS];
    int hit_count;
    HitKind hov_kind;
    uint32_t hov_u32;
    int hov_idx;

    /* Toast */
    char toast_msg[256];
    double toast_until;
    double last_dl_poll;
};

static double mono_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void safe_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool pt_in(double px, double py, double x, double y, double w, double h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

static cairo_surface_t *fetch_cover(UiApp *ui, const char *path, int tw, int th) {
    if (!path || !*path) return NULL;
    if (ui->sync_covers) return covers_get_sync(ui->cc, path, tw, th);
    return covers_get(ui->cc, path, tw, th);
}

static void request_redraw(UiApp *ui) {
    if (ui && ui->win) wl_win_request_redraw(ui->win);
}

void ui_toast(UiApp *ui, const char *msg) {
    if (!ui || !msg) return;
    safe_copy(ui->toast_msg, sizeof(ui->toast_msg), msg);
    ui->toast_until = mono_sec() + 3.5;
    request_redraw(ui);
}

/* ---------- Hit Testing ---------- */

static void hits_clear(UiApp *ui) {
    ui->hit_count = 0;
}

static void hit_add(UiApp *ui, HitKind kind, double x, double y, double w, double h,
                    uint32_t u32, int idx, WlCursorKind cursor) {
    if (ui->hit_count >= MAX_HITS) return;
    ui->hits[ui->hit_count++] = (HitRect){
        .kind = kind, .x = x, .y = y, .w = w, .h = h,
        .u32 = u32, .idx = idx, .cursor = cursor,
    };
}

static int hit_find(const UiApp *ui, double px, double py) {
    /* Reverse order so top-most overlays/buttons win */
    for (int i = ui->hit_count - 1; i >= 0; i--) {
        const HitRect *h = &ui->hits[i];
        if (pt_in(px, py, h->x, h->y, h->w, h->h)) return i;
    }
    return -1;
}

static bool is_hovered(const UiApp *ui, HitKind kind, uint32_t u32, int idx) {
    if (!ui->ptr_inside || ui->hov_kind == HIT_NONE) return false;
    return ui->hov_kind == kind && ui->hov_u32 == u32 && ui->hov_idx == idx;
}

static bool sync_hover(UiApp *ui) {
    HitKind nk = HIT_NONE;
    uint32_t nu = 0;
    int ni = 0;
    WlCursorKind nc = CURSOR_DEFAULT;
    if (ui->ptr_inside) {
        int hi = hit_find(ui, ui->ptr_x, ui->ptr_y);
        if (hi >= 0) {
            nk = ui->hits[hi].kind;
            nu = ui->hits[hi].u32;
            ni = ui->hits[hi].idx;
            nc = ui->hits[hi].cursor;
        }
    }
    if (ui->win) wl_win_set_cursor(ui->win, nc);
    if (nk != ui->hov_kind || nu != ui->hov_u32 || ni != ui->hov_idx) {
        ui->hov_kind = nk;
        ui->hov_u32 = nu;
        ui->hov_idx = ni;
        return true;
    }
    return false;
}

static bool is_hovered_xy(const UiApp *ui, double x, double y, double w, double h) {
    if (!ui->ptr_inside) return false;
    if (ui->settings_open || ui->picker != PICKER_NONE || ui->ctx_open || ui->modal != MODAL_NONE) return false;
    return pt_in(ui->ptr_x, ui->ptr_y, x, y, w, h);
}

/* ---------- Navigation & Filtering ---------- */

static void commit_detail_args(UiApp *ui) {
    if (ui->cur.kind != VIEW_DETAIL) return;
    Game *g = steam_find_game(ui->st, ui->cur.appid);
    if (!g) return;
    if (strcmp(g->launch_args, ui->te_detail_args.buf) != 0) {
        safe_copy(g->launch_args, sizeof(g->launch_args), ui->te_detail_args.buf);
        g->has_override = true;
        if (g->is_nonsteam && !g->from_steam_shortcuts) {
            steam_add_or_update_nonsteam(ui->st, g->appid, g->name, g->nonsteam_exe,
                                         g->nonsteam_workdir, g->proton_name, g->launch_args,
                                         g->use_gamemode, g->use_mangohud, g->use_gamescope, NULL);
        } else {
            steam_save_config(ui->st);
        }
    }
}

static void format_short_steam_path(const char *full, char *out, size_t cap) {
    if (!full || !*full) { safe_copy(out, cap, "Not installed"); return; }
    const char *sa = strstr(full, "steamapps/");
    if (sa) { safe_copy(out, cap, sa); return; }
    const char *home = getenv("HOME");
    if (home && *home) {
        size_t hl = strlen(home);
        if (strncmp(full, home, hl) == 0 && full[hl] == '/') {
            snprintf(out, cap, "~%s", full + hl);
            return;
        }
    }
    safe_copy(out, cap, full);
}

static void format_commas(uint32_t v, char *out, size_t cap) {
    if (v >= 1000000) snprintf(out, cap, "%u,%03u,%03u", v / 1000000, (v / 1000) % 1000, v % 1000);
    else if (v >= 1000) snprintf(out, cap, "%u,%03u", v / 1000, v % 1000);
    else snprintf(out, cap, "%u", v);
}

static const char *store_sort_label(StoreSort s) {
    switch (s) {
    case STORE_SORT_TOP_SELLERS: return "Top Sellers";
    case STORE_SORT_POPULAR:     return "Popular";
    case STORE_SORT_TOP_RATED:   return "Top Rated";
    case STORE_SORT_TRENDING:    return "Trending";
    case STORE_SORT_NEWEST:      return "Newest";
    }
    return "Top Sellers";
}

static const char *store_price_label(StorePriceFilter p) {
    switch (p) {
    case STORE_PRICE_ANY:      return "Any price";
    case STORE_PRICE_ON_SALE:  return "On Sale";
    case STORE_PRICE_50_OFF:   return "50%+ Off";
    case STORE_PRICE_UNDER_50: return "Under R$50";
    case STORE_PRICE_FREE:     return "Free";
    }
    return "Any price";
}

static void trigger_store_view_fetch(UiApp *ui, bool force) {
    if (!ui->sc) return;
    if (!store_is_wishlist_loaded(ui->sc)) store_req_wishlist(ui->sc, false);
    if (ui->store_q.tab == STORE_TAB_DISCOVER) {
        store_req_discover(ui->sc, force);
    } else if (ui->store_q.tab == STORE_TAB_SEARCH) {
        if (ui->te_store_search.len > 0) store_req_search(ui->sc, ui->te_store_search.buf);
    } else {
        store_req_browse(ui->sc, ui->store_q, force);
    }
}

static void navigate_to(UiApp *ui, NavTarget tgt, bool push_hist);

static void open_store_genre(UiApp *ui, uint32_t tagid) {
    ui->store_q.tab = STORE_TAB_BROWSE;
    ui->store_q.tagid = tagid;
    ui->store_q.sort = STORE_SORT_TOP_SELLERS;
    ui->store_q.price = STORE_PRICE_ANY;
    if (ui->cur.kind != VIEW_STORE) {
        navigate_to(ui, (NavTarget){ .kind = VIEW_STORE }, true);
    } else {
        ui->main_scroll = 0.0;
        trigger_store_view_fetch(ui, false);
        request_redraw(ui);
    }
}

static void load_detail_if_needed(UiApp *ui) {
    if (ui->cur.kind != VIEW_DETAIL) return;
    if (ui->detail_loaded_appid == ui->cur.appid) return;
    steam_detail_free(&ui->detail);
    Game *g = steam_find_game(ui->st, ui->cur.appid);
    if (g) {
        steam_load_detail(ui->st, g, &ui->detail);
        te_set(&ui->te_detail_args, g->launch_args);
        ui->detail_loaded_appid = g->appid;
    } else {
        ui->detail_loaded_appid = 0;
    }
    ui->uninstall_armed = false;
    ui->ach_filter = 0;
}

static void navigate_to(UiApp *ui, NavTarget tgt, bool push_hist) {
    commit_detail_args(ui);
    if (ui->focus == FOCUS_DETAIL_ARGS || ui->focus == FOCUS_STORE_SEARCH) ui->focus = FOCUS_NONE;
    ui->picker = PICKER_NONE;
    ui->ctx_open = false;
    if (ui->modal == MODAL_GAME_PROPS) ui->modal = MODAL_NONE;
    ui->uninstall_armed = false;

    if (push_hist) {
        if (ui->hist_pos + 1 < MAX_HIST) {
            ui->hist_pos++;
            ui->hist[ui->hist_pos] = tgt;
            ui->hist_len = ui->hist_pos + 1;
        } else {
            memmove(&ui->hist[0], &ui->hist[1], (MAX_HIST - 1) * sizeof(NavTarget));
            ui->hist[MAX_HIST - 1] = tgt;
            ui->hist_pos = MAX_HIST - 1;
            ui->hist_len = MAX_HIST;
        }
    }
    ui->cur = tgt;
    ui->main_scroll = 0.0;
    ui->list_dirty = true;
    if (tgt.kind == VIEW_DETAIL) {
        load_detail_if_needed(ui);
    } else if (!ui->sync_covers && ui->sc) {
        if (tgt.kind == VIEW_STORE) {
            trigger_store_view_fetch(ui, false);
        } else if (tgt.kind == VIEW_WISHLIST) {
            store_req_wishlist(ui->sc, false);
        } else if (tgt.kind == VIEW_STORE_DETAIL && tgt.appid != 0) {
            const StoreDetail *sd = store_get_detail(ui->sc);
            if (!sd || !sd->loaded || sd->base.appid != tgt.appid)
                store_req_detail(ui->sc, tgt.appid);
            if (!store_is_wishlist_loaded(ui->sc))
                store_req_wishlist(ui->sc, false);
        }
    }
    request_redraw(ui);
}

static void nav_back(UiApp *ui) {
    if (ui->hist_pos > 0) {
        ui->hist_pos--;
        navigate_to(ui, ui->hist[ui->hist_pos], false);
    }
}

static void nav_forward(UiApp *ui) {
    if (ui->hist_pos + 1 < ui->hist_len) {
        ui->hist_pos++;
        navigate_to(ui, ui->hist[ui->hist_pos], false);
    }
}

static const SteamState *g_sort_st = NULL;
static SortMode g_sort_mode = SORT_RECENT;

static int cmp_game_idx(const void *a, const void *b) {
    const Game *ga = &g_sort_st->games[*(const size_t *)a];
    const Game *gb = &g_sort_st->games[*(const size_t *)b];

    switch (g_sort_mode) {
    case SORT_RECENT:
        if (ga->is_running != gb->is_running) return ga->is_running ? -1 : 1;
        if (ga->last_played != gb->last_played) return ga->last_played > gb->last_played ? -1 : 1;
        if (ga->is_installed != gb->is_installed) return ga->is_installed ? -1 : 1;
        return strcasecmp(ga->name, gb->name);
    case SORT_NAME:
        return strcasecmp(ga->name, gb->name);
    case SORT_PLAYTIME:
        if (ga->playtime_min != gb->playtime_min) return ga->playtime_min > gb->playtime_min ? -1 : 1;
        return strcasecmp(ga->name, gb->name);
    case SORT_SIZE:
        if (ga->size_on_disk != gb->size_on_disk) return ga->size_on_disk > gb->size_on_disk ? -1 : 1;
        return strcasecmp(ga->name, gb->name);
    }
    return 0;
}

static void rebuild_filtered(UiApp *ui) {
    if (!ui->list_dirty) return;
    ui->list_dirty = false;
    ui->filtered_count = 0;

    const char *q = ui->te_filter.buf;
    bool has_q = (q[0] != '\0');
    const Collection *col = (ui->cur.kind == VIEW_COLLECTION && ui->cur.col_idx < ui->st->col_count)
                                ? &ui->st->collections[ui->cur.col_idx]
                                : NULL;

    for (size_t i = 0; i < ui->st->game_count; i++) {
        const Game *g = &ui->st->games[i];
        if (g->is_hidden && ui->cur.kind != VIEW_COLLECTION) continue;

        bool match = false;
        switch (ui->cur.kind) {
        case VIEW_INSTALLED: match = g->is_installed; break;
        case VIEW_RECENT:    match = (g->last_played > 0 || g->is_running); break;
        case VIEW_ALL:       match = true; break;
        case VIEW_NONSTEAM:  match = g->is_nonsteam; break;
        case VIEW_FAVORITES: match = g->is_favorite; break;
        case VIEW_COLLECTION: match = col && steam_game_in_collection(col, g->appid); break;
        default: break;
        }
        if (!match) continue;
        if (has_q) {
            if (!strcasestr(g->name, q) && !strcasestr(g->developer, q)) continue;
        }

        if (ui->filtered_count == ui->filtered_cap) {
            size_t ncap = ui->filtered_cap ? ui->filtered_cap * 2 : 256;
            size_t *na = realloc(ui->filtered, ncap * sizeof(size_t));
            if (!na) break;
            ui->filtered = na;
            ui->filtered_cap = ncap;
        }
        ui->filtered[ui->filtered_count++] = i;
    }

    if (ui->filtered_count > 1) {
        g_sort_st = ui->st;
        g_sort_mode = (ui->cur.kind == VIEW_RECENT) ? SORT_RECENT : ui->st->config.sort_mode;
        qsort(ui->filtered, ui->filtered_count, sizeof(size_t), cmp_game_idx);
    }
}

/* ---------- Common Drawing Helpers ---------- */

static void draw_button(UiApp *ui, cairo_t *cr, double x, double y, double w, double h,
                        const char *label, VecGlyph icon, bool has_icon,
                        bool primary, bool danger, bool hovered, bool disabled) {
    Theme *t = &ui->r->theme;
    Color bg = primary ? (hovered ? (Color){0.155, 0.155, 0.185, 1.0} : (Color){0.115, 0.115, 0.140, 1.0})
                       : (hovered ? t->surface_hover : t->surface);
    Color bd = danger ? t->danger
                      : (primary ? (hovered ? t->border_hover : t->border_strong)
                                 : (hovered ? t->border_strong : t->border));
    Color fg = disabled ? t->dim : (danger ? t->danger : (primary ? t->fg_bright : t->fg));

    cr_fill_rounded(cr, x, y, w, h, t->inner_radius, bg);
    cr_stroke_rounded(cr, x, y, w, h, t->inner_radius, 1.0, bd);

    double tw = cr_text_width(ui->r, cr, 12.0, primary, label);
    double total_w = tw + (has_icon ? 18.0 : 0.0);
    double sx = x + (w - total_w) * 0.5;
    double cy = y + h * 0.5;
    if (has_icon) {
        cr_draw_glyph(cr, icon, sx + 6.0, cy, 12.0, fg);
        sx += 18.0;
    }
    cr_draw_text_mid(ui->r, cr, sx, cy, w - 12.0, 12.0, primary, fg, ALIGN_LEFT, label);
}

static void draw_quiet_button(UiApp *ui, cairo_t *cr, double x, double y, double w, double h,
                              const char *label, VecGlyph icon, bool has_icon,
                              bool active, bool hovered, bool accent_icon) {
    Theme *t = &ui->r->theme;
    if (active || hovered) {
        cr_fill_rounded(cr, x, y, w, h, t->inner_radius, t->surface_hover);
    }
    Color fg = (active || hovered) ? t->fg_bright : t->muted;
    Color ic = accent_icon ? t->accent : fg;
    double tw = cr_text_width(ui->r, cr, 12.0, false, label);
    double total_w = tw + (has_icon ? 18.0 : 0.0);
    double sx = x + (w - total_w) * 0.5;
    double cy = y + h * 0.5;
    if (has_icon) {
        cr_draw_glyph(cr, icon, sx + 6.0, cy, 12.0, ic);
        sx += 18.0;
    }
    cr_draw_text_mid(ui->r, cr, sx, cy, w - 10.0, 12.0, false, fg, ALIGN_LEFT, label);
}

static void draw_picker_trigger(UiApp *ui, cairo_t *cr, double x, double y, double w, double h,
                                const char *value, bool hovered, bool open, bool disabled) {
    Theme *t = &ui->r->theme;
    /* Specimen 03: quiet text + chevron at rest; flat neutral fill only on hover/open (zero <select> border) */
    if (!disabled && (hovered || open)) {
        cr_fill_rounded(cr, x, y, w, h, t->inner_radius, t->surface_hover);
    }
    cr_draw_text_mid(ui->r, cr, x + 8.0, y + h * 0.5, w - 26.0, 11.5, false,
                     disabled ? t->dim : ((hovered || open) ? t->fg_bright : t->fg), ALIGN_RIGHT, value);
    cr_draw_glyph(cr, open ? GLYPH_CHEVRON_UP : GLYPH_CHEVRON_DOWN,
                  x + w - 10.0, y + h * 0.5, 10.0, disabled ? t->dim : t->muted);
}

static const char *sort_label(SortMode m) {
    switch (m) {
    case SORT_RECENT:   return "Recent";
    case SORT_NAME:     return "Name";
    case SORT_PLAYTIME: return "Playtime";
    case SORT_SIZE:     return "Size";
    }
    return "Recent";
}

static void format_proton_display(const SteamState *st, const char *proton_name, char *out, size_t cap) {
    if (proton_name && *proton_name) {
        safe_copy(out, cap, proton_name);
        return;
    }
    if (st->config.default_proton[0]) {
        snprintf(out, cap, "Auto (%s)", st->config.default_proton);
    } else if (st->proton_count > 0) {
        snprintf(out, cap, "Auto (%s)", st->protons[0].name);
    } else {
        snprintf(out, cap, "Auto");
    }
}

/* ---------- Top Bar ---------- */

static void draw_topbar(UiApp *ui, cairo_t *cr) {
    Theme *t = &ui->r->theme;
    double mid_y = TOPBAR_H * 0.5;
    cr_set_color(cr, t->bg);
    cairo_rectangle(cr, 0, 0, ui->lw, TOPBAR_H);
    cairo_fill(cr);
    cr_hline(cr, 0, ui->lw, TOPBAR_H - 0.5, t->border);

    /* Back / Forward buttons */
    bool can_back = (ui->hist_pos > 0);
    bool can_fwd = (ui->hist_pos + 1 < ui->hist_len);
    double bx = 10.0, by = 8.0;

    if (can_back) hit_add(ui, HIT_BACK, bx, by, 26, 26, 0, 0, CURSOR_POINTER);
    bool hb = can_back && is_hovered(ui, HIT_BACK, 0, 0);
    if (hb) cr_fill_rounded(cr, bx, by, 26, 26, 5, t->surface_hover);
    cr_draw_glyph(cr, GLYPH_BACK, bx + 13, by + 13, 12, can_back ? (hb ? t->fg_bright : t->muted) : t->dim);

    double fx = bx + 28.0;
    if (can_fwd) hit_add(ui, HIT_FORWARD, fx, by, 26, 26, 0, 0, CURSOR_POINTER);
    bool hf = can_fwd && is_hovered(ui, HIT_FORWARD, 0, 0);
    if (hf) cr_fill_rounded(cr, fx, by, 26, 26, 5, t->surface_hover);
    cr_draw_glyph(cr, GLYPH_FORWARD, fx + 13, by + 13, 12, can_fwd ? (hf ? t->fg_bright : t->muted) : t->dim);

    /* Breadcrumb */
    double cx = fx + 36.0;
    const char *parent = NULL;
    char current[192] = {0};
    switch (ui->cur.kind) {
    case VIEW_INSTALLED: safe_copy(current, sizeof(current), "Installed"); break;
    case VIEW_RECENT:    safe_copy(current, sizeof(current), "Recent"); break;
    case VIEW_ALL:       safe_copy(current, sizeof(current), "All Games"); break;
    case VIEW_DOWNLOADS: safe_copy(current, sizeof(current), "Downloads"); break;
    case VIEW_NONSTEAM:  safe_copy(current, sizeof(current), "Non-Steam"); break;
    case VIEW_STORE:
        if (ui->store_q.tab == STORE_TAB_BROWSE && ui->store_q.tagid > 0) {
            parent = "Store";
            safe_copy(current, sizeof(current), store_category_name(ui->store_q.tagid));
        } else if (ui->store_q.tab == STORE_TAB_SEARCH && store_get_search_query(ui->sc)[0]) {
            parent = "Store";
            snprintf(current, sizeof(current), "\"%.160s\"", store_get_search_query(ui->sc));
        } else {
            safe_copy(current, sizeof(current), "Store");
        }
        break;
    case VIEW_WISHLIST:  safe_copy(current, sizeof(current), "Wishlist"); break;
    case VIEW_STORE_DETAIL: {
        parent = "Store";
        const StoreDetail *sd = store_get_detail(ui->sc);
        safe_copy(current, sizeof(current), (sd && sd->base.name[0]) ? sd->base.name : "Store Item");
        break;
    }
    case VIEW_FAVORITES: parent = "Collections"; safe_copy(current, sizeof(current), "Favorites"); break;
    case VIEW_COLLECTION:
        parent = "Collections";
        if (ui->cur.col_idx < ui->st->col_count) safe_copy(current, sizeof(current), ui->st->collections[ui->cur.col_idx].name);
        break;
    case VIEW_DETAIL: {
        Game *g = steam_find_game(ui->st, ui->cur.appid);
        parent = (g && g->is_nonsteam) ? "Non-Steam" : ((g && g->is_installed) ? "Installed" : "All Games");
        safe_copy(current, sizeof(current), g ? g->name : "Game");
        break;
    }
    case VIEW_PROFILE: safe_copy(current, sizeof(current), "Profile"); break;
    }

    if (parent) {
        double pw = cr_text_width(ui->r, cr, 12.0, false, parent);
        hit_add(ui, HIT_BREADCRUMB_PARENT, cx - 4, 8, pw + 8, 26, 0, 0, CURSOR_POINTER);
        bool hp = is_hovered(ui, HIT_BREADCRUMB_PARENT, 0, 0);
        cr_draw_text_mid(ui->r, cr, cx, mid_y, pw + 4, 12.0, false, hp ? t->fg_bright : t->muted, ALIGN_LEFT, parent);
        cx += pw + 8.0;
        cr_draw_text_mid(ui->r, cr, cx, mid_y, 14, 12.0, false, t->dim, ALIGN_LEFT, "/");
        cx += 14.0;
    }

    /* Right controls: Settings gear, Refresh, Filter, conditional Live Steam pill */
    double rx = ui->lw - 12.0;

    /* Settings gear */
    rx -= 28.0;
    hit_add(ui, HIT_SETTINGS_BTN, rx, 7, 28, 28, 0, 0, CURSOR_POINTER);
    bool hs = ui->settings_open || is_hovered(ui, HIT_SETTINGS_BTN, 0, 0);
    if (hs) cr_fill_rounded(cr, rx, 7, 28, 28, 5, t->surface_hover);
    cr_draw_glyph(cr, GLYPH_GEAR, rx + 14, 21, 13.5, hs ? t->fg_bright : t->muted);

    /* Refresh */
    rx -= 32.0;
    hit_add(ui, HIT_REFRESH, rx, 7, 28, 28, 0, 0, CURSOR_POINTER);
    bool hr = is_hovered(ui, HIT_REFRESH, 0, 0);
    if (hr) cr_fill_rounded(cr, rx, 7, 28, 28, 5, t->surface_hover);
    cr_draw_glyph(cr, GLYPH_REFRESH, rx + 14, 21, 13.0, hr ? t->fg_bright : t->muted);

    /* Filter box (only on views it actually filters: Library & Wishlist) */
    bool show_filter = (ui->cur.kind != VIEW_STORE && ui->cur.kind != VIEW_STORE_DETAIL &&
                        ui->cur.kind != VIEW_DETAIL && ui->cur.kind != VIEW_PROFILE &&
                        ui->cur.kind != VIEW_DOWNLOADS);
    if (show_filter) {
        bool filt_active = (ui->focus == FOCUS_FILTER || ui->te_filter.len > 0);
        double fw = filt_active ? 196.0 : 84.0;
        rx -= (fw + 10.0);
        hit_add(ui, HIT_FILTER_BOX, rx, 7, fw, 28, 0, 0, filt_active ? CURSOR_TEXT : CURSOR_POINTER);
        if (filt_active) {
            te_draw(&ui->te_filter, ui->r, cr, rx, 7, fw, 28, 11.5, ui->focus == FOCUS_FILTER, "Filter games...");
            if (ui->te_filter.len > 0) {
                double clx = rx + fw - 22.0;
                hit_add(ui, HIT_FILTER_CLEAR, clx, 9, 20, 24, 0, 0, CURSOR_POINTER);
                bool hcl = is_hovered(ui, HIT_FILTER_CLEAR, 0, 0);
                cr_draw_glyph(cr, GLYPH_CLOSE, clx + 10, 21, 9.5, hcl ? t->fg_bright : t->muted);
            }
        } else {
            bool hfi = is_hovered(ui, HIT_FILTER_BOX, 0, 0);
            if (hfi) cr_fill_rounded(cr, rx, 7, fw, 28, 5, t->surface_hover);
            cr_draw_text_mid(ui->r, cr, rx + 10, mid_y, fw - 30, 11.5, false, hfi ? t->fg_bright : t->muted, ALIGN_LEFT, "Filter");
            cr_draw_glyph(cr, GLYPH_SEARCH, rx + fw - 16, mid_y, 12.0, hfi ? t->fg_bright : t->muted);
        }
    }

    /* Conditional live status pill (only when Steam or a game is active) */
    if (ui->st->running_appid != 0 || ui->st->active_downloads > 0 || ui->st->steam_running) {
        char pill[96];
        bool rose = false;
        if (ui->st->running_appid != 0) {
            Game *rg = steam_find_game(ui->st, ui->st->running_appid);
            snprintf(pill, sizeof(pill), "Playing %.80s", rg ? rg->name : "Game");
            rose = true;
        } else if (ui->st->active_downloads > 0) {
            char sp[32];
            fmt_bytes((uint64_t)ui->st->total_dl_bps, sp, sizeof(sp));
            snprintf(pill, sizeof(pill), "Downloading · %s/s", sp);
            rose = true;
        } else {
            snprintf(pill, sizeof(pill), "Steam running");
        }
        double pw = cr_text_width(ui->r, cr, 11.0, false, pill) + 28.0;
        if (pw > 220.0) pw = 220.0;
        rx -= (pw + 10.0);
        hit_add(ui, HIT_STATUS_PILL, rx, 8, pw, 26, 0, 0, CURSOR_POINTER);
        bool hp = is_hovered(ui, HIT_STATUS_PILL, 0, 0);
        cr_fill_rounded(cr, rx, 8, pw, 26, 5, hp ? t->surface_hover : t->surface);
        cr_stroke_rounded(cr, rx, 8, pw, 26, 5, 1.0, hp ? t->border_strong : t->border);
        cr_set_color(cr, rose ? t->accent : t->muted);
        cairo_arc(cr, rx + 11.0, mid_y, 3.2, 0, 2 * M_PI);
        cairo_fill(cr);
        cr_draw_text_mid(ui->r, cr, rx + 20.0, mid_y, pw - 26.0, 11.0, false, rose ? t->fg_bright : t->muted, ALIGN_LEFT, pill);
    }

    /* Draw breadcrumb current title clipped cleanly before right controls */
    double avail_bc = rx - cx - 16.0;
    if (avail_bc > 32.0) {
        cr_draw_text_mid(ui->r, cr, cx, mid_y, avail_bc, 12.0, false, t->fg_bright, ALIGN_LEFT, current);
    }
}

/* ---------- Sidebar ---------- */

static void draw_sb_item(UiApp *ui, cairo_t *cr, double y, HitKind hk, uint32_t u32, int idx,
                         VecGlyph glyph, bool has_glyph, const char *label, const char *badge,
                         bool active, bool badge_rose) {
    Theme *t = &ui->r->theme;
    double x = 8.0, w = SIDEBAR_W - 16.0, h = 30.0;
    double cy = y + h * 0.5;
    hit_add(ui, hk, x, y, w, h, u32, idx, CURSOR_POINTER);
    bool hov = is_hovered(ui, hk, u32, idx);
    if (active || hov) cr_fill_rounded(cr, x, y, w, h, 6.0, t->surface_hover);

    Color fg = active ? t->fg_bright : (hov ? t->fg_bright : t->fg);
    Color ic = active ? t->fg_bright : (hov ? t->fg : t->muted);
    double tx = x + 10.0;
    if (has_glyph) {
        cr_draw_glyph(cr, glyph, x + 17.0, cy, 13.0, ic);
        tx = x + 32.0;
    }

    double bw = 0.0;
    if (badge && *badge) {
        bw = cr_text_width(ui->r, cr, 10.5, badge_rose, badge) + 8.0;
        cr_draw_text_mid(ui->r, cr, x + w - 10.0 - bw, cy, bw, 10.5, badge_rose,
                         badge_rose ? t->accent : t->muted, ALIGN_RIGHT, badge);
    }
    cr_draw_text_mid(ui->r, cr, tx, cy, (x + w - 10.0 - bw) - tx, 12.0, false, fg, ALIGN_LEFT, label);
}

static void draw_sidebar(UiApp *ui, cairo_t *cr) {
    Theme *t = &ui->r->theme;
    double sy = TOPBAR_H;
    double sh = ui->lh - TOPBAR_H;

    cr_set_color(cr, t->bg);
    cairo_rectangle(cr, 0, sy, SIDEBAR_W, sh);
    cairo_fill(cr);
    cr_vline(cr, SIDEBAR_W - 0.5, sy, ui->lh, t->border);

    /* Compute counts */
    int c_inst = 0, c_rec = 0, c_all = 0, c_ns = 0, c_fav = 0, c_dl = 0;
    for (size_t i = 0; i < ui->st->game_count; i++) {
        const Game *g = &ui->st->games[i];
        if (g->is_hidden) continue;
        c_all++;
        if (g->is_installed) c_inst++;
        if (g->last_played > 0 || g->is_running) c_rec++;
        if (g->is_nonsteam) c_ns++;
        if (g->is_favorite) c_fav++;
        if (g->is_downloading || g->update_required) c_dl++;
    }

    char b_inst[16], b_rec[16], b_all[16], b_dl[16], b_ns[16], b_fav[16];
    snprintf(b_inst, sizeof(b_inst), "%d", c_inst);
    snprintf(b_rec, sizeof(b_rec), "%d", c_rec);
    snprintf(b_all, sizeof(b_all), "%d", c_all);
    if (c_dl > 0) snprintf(b_dl, sizeof(b_dl), "%d", c_dl);
    else b_dl[0] = '\0';
    snprintf(b_ns, sizeof(b_ns), "%d", c_ns);
    snprintf(b_fav, sizeof(b_fav), "%d", c_fav);

    double y = sy + 10.0;
    draw_sb_item(ui, cr, y, HIT_NAV_INSTALLED, 0, 0, GLYPH_GAMEPAD, true, "Installed", b_inst,
                 ui->cur.kind == VIEW_INSTALLED, false); y += 32.0;
    draw_sb_item(ui, cr, y, HIT_NAV_RECENT, 0, 0, GLYPH_CLOCK, true, "Recent", b_rec,
                 ui->cur.kind == VIEW_RECENT, false); y += 32.0;
    draw_sb_item(ui, cr, y, HIT_NAV_ALL, 0, 0, GLYPH_LIBRARY, true, "All Games", b_all,
                 ui->cur.kind == VIEW_ALL, false); y += 32.0;
    draw_sb_item(ui, cr, y, HIT_NAV_DOWNLOADS, 0, 0, GLYPH_DOWNLOAD, true, "Downloads", b_dl,
                 ui->cur.kind == VIEW_DOWNLOADS, ui->st->active_downloads > 0); y += 32.0;
    draw_sb_item(ui, cr, y, HIT_NAV_NONSTEAM, 0, 0, GLYPH_FOLDER, true, "Non-Steam", b_ns,
                 ui->cur.kind == VIEW_NONSTEAM, false); y += 32.0;

    y += 5.0;
    cr_hline(cr, 12.0, SIDEBAR_W - 12.0, y + 0.5, t->border);
    y += 9.0;

    char b_wl[24] = {0};
    bool wl_rose = false;
    if (store_is_wishlist_loaded(ui->sc)) {
        int scnt = store_wishlist_sale_count(ui->sc);
        size_t wcnt = 0;
        store_get_wishlist(ui->sc, &wcnt);
        if (scnt > 0) { snprintf(b_wl, sizeof(b_wl), "%d sale", scnt); wl_rose = true; }
        else if (wcnt > 0) snprintf(b_wl, sizeof(b_wl), "%zu", wcnt);
    }
    draw_sb_item(ui, cr, y, HIT_NAV_STORE, 0, 0, GLYPH_STORE, true, "Store", NULL,
                 ui->cur.kind == VIEW_STORE || ui->cur.kind == VIEW_STORE_DETAIL, false); y += 32.0;
    draw_sb_item(ui, cr, y, HIT_NAV_WISHLIST, 0, 0, GLYPH_BOOKMARK, true, "Wishlist", b_wl,
                 ui->cur.kind == VIEW_WISHLIST, wl_rose); y += 32.0;

    y += 5.0;
    cr_hline(cr, 12.0, SIDEBAR_W - 12.0, y + 0.5, t->border);
    y += 11.0;

    /* Collections section header + '+' button */
    cr_draw_text_mid(ui->r, cr, 18.0, y + 7.0, SIDEBAR_W - 52.0, 10.5, false, t->muted, ALIGN_LEFT, "Collections");
    hit_add(ui, HIT_NAV_NEW_COL, SIDEBAR_W - 32.0, y - 4.0, 22, 22, 0, 0, CURSOR_POINTER);
    bool hnc = is_hovered(ui, HIT_NAV_NEW_COL, 0, 0);
    if (hnc) cr_fill_rounded(cr, SIDEBAR_W - 32.0, y - 4.0, 22, 22, 4, t->surface_hover);
    cr_draw_glyph(cr, GLYPH_PLUS, SIDEBAR_W - 21.0, y + 7.0, 10.5, hnc ? t->fg_bright : t->muted);
    y += 22.0;

    /* Scrollable Collections list (between y and profile footer) */
    double list_top = y;
    double list_bot = ui->lh - PROFILE_H;
    double list_h = list_bot - list_top;
    double total_h = (double)(1 + ui->st->col_count) * 30.0 + 10.0;
    ui->sb_max_scroll = total_h > list_h ? (total_h - list_h) : 0.0;
    if (ui->sb_scroll > ui->sb_max_scroll) ui->sb_scroll = ui->sb_max_scroll;
    if (ui->sb_scroll < 0.0) ui->sb_scroll = 0.0;

    cairo_save(cr);
    cairo_rectangle(cr, 0, list_top, SIDEBAR_W - 1.0, list_h > 0 ? list_h : 0);
    cairo_clip(cr);

    double cy = list_top - ui->sb_scroll;
    if (cy + 30.0 > list_top && cy < list_bot) {
        draw_sb_item(ui, cr, cy, HIT_NAV_FAVORITES, 0, 0, GLYPH_HEART, true, "Favorites", b_fav,
                     ui->cur.kind == VIEW_FAVORITES, false);
    }
    cy += 30.0;

    for (size_t i = 0; i < ui->st->col_count; i++) {
        if (cy + 30.0 > list_top && cy < list_bot) {
            char cb[16];
            snprintf(cb, sizeof(cb), "%zu", ui->st->collections[i].count);
            bool act = (ui->cur.kind == VIEW_COLLECTION && ui->cur.col_idx == i);
            draw_sb_item(ui, cr, cy, HIT_NAV_COLLECTION, 0, (int)i, GLYPH_GAMEPAD, false,
                         ui->st->collections[i].name, cb, act, false);
        }
        cy += 30.0;
    }
    cairo_restore(cr);

    /* Bottom pinned Profile row */
    double py = ui->lh - PROFILE_H;
    cr_hline(cr, 0, SIDEBAR_W - 1.0, py + 0.5, t->border);
    hit_add(ui, HIT_NAV_PROFILE, 6.0, py + 6.0, SIDEBAR_W - 13.0, PROFILE_H - 12.0, 0, 0, CURSOR_POINTER);
    bool hp = (ui->cur.kind == VIEW_PROFILE) || is_hovered(ui, HIT_NAV_PROFILE, 0, 0);
    if (hp) cr_fill_rounded(cr, 6.0, py + 6.0, SIDEBAR_W - 13.0, PROFILE_H - 12.0, 6.0, t->surface_hover);

    int av_px = (int)lround(28.0 * ui->scale);
    cairo_surface_t *av = fetch_cover(ui, ui->st->avatar_path, av_px, av_px);
    cr_draw_avatar(ui->r, cr, av, 28.0, py + PROFILE_H * 0.5, 13.5, ui->scale);

    const char *pname = ui->st->persona_name[0] ? ui->st->persona_name : "Profile";
    cr_draw_text(ui->r, cr, 48.0, py + 11.0, SIDEBAR_W - 58.0, 12.0, false,
                 hp ? t->fg_bright : t->fg, ALIGN_LEFT, pname);
    char psub[48];
    snprintf(psub, sizeof(psub), "%d installed · %d games", c_inst, c_all);
    cr_draw_text(ui->r, cr, 48.0, py + 27.0, SIDEBAR_W - 58.0, 10.0, false, t->muted, ALIGN_LEFT, psub);
}

/* ---------- Library View (Poster Grid & Compact List) ---------- */

static void draw_library_view(UiApp *ui, cairo_t *cr, double mx, double my, double mw, double mh) {
    Theme *t = &ui->r->theme;
    rebuild_filtered(ui);

    /* Header toolbar */
    double hdr_h = 48.0;
    const char *title = "Library";
    switch (ui->cur.kind) {
    case VIEW_INSTALLED: title = "Installed"; break;
    case VIEW_RECENT:    title = "Recent"; break;
    case VIEW_ALL:       title = "All Games"; break;
    case VIEW_NONSTEAM:  title = "Non-Steam"; break;
    case VIEW_FAVORITES: title = "Favorites"; break;
    case VIEW_COLLECTION:
        if (ui->cur.col_idx < ui->st->col_count) title = ui->st->collections[ui->cur.col_idx].name;
        break;
    default: break;
    }

    uint64_t total_disk = 0;
    for (size_t i = 0; i < ui->filtered_count; i++) total_disk += ui->st->games[ui->filtered[i]].size_on_disk;

    cr_draw_text_mid(ui->r, cr, mx + 24.0, my + hdr_h * 0.5, mw - 360.0, 16.0, true, t->fg_bright, ALIGN_LEFT, title);
    double tw = cr_text_width(ui->r, cr, 16.0, true, title);

    char meta[96];
    if (total_disk > 0) {
        char szs[32];
        fmt_bytes(total_disk, szs, sizeof(szs));
        snprintf(meta, sizeof(meta), "%zu %s · %s", ui->filtered_count,
                 ui->filtered_count == 1 ? "game" : "games", szs);
    } else {
        snprintf(meta, sizeof(meta), "%zu %s", ui->filtered_count,
                 ui->filtered_count == 1 ? "game" : "games");
    }
    cr_draw_text_mid(ui->r, cr, mx + 24.0 + tw + 12.0, my + hdr_h * 0.5 + 1.0, 220.0, 11.0, false, t->muted, ALIGN_LEFT, meta);

    /* Right controls: View toggle (Grid/List), Sort picker, + Add Game (Non-Steam) */
    double rx = mx + mw - 24.0;
    double ctl_y = my + 10.0;

    /* Flat Grid / List view icons (matching wlfm header — zero outer pill border) */
    rx -= 58.0;
    hit_add(ui, HIT_VIEW_GRID, rx, ctl_y, 28, 28, 0, 0, CURSOR_POINTER);
    hit_add(ui, HIT_VIEW_LIST, rx + 30, ctl_y, 28, 28, 0, 0, CURSOR_POINTER);
    bool g_act = !ui->st->config.list_view;
    bool l_act = ui->st->config.list_view;
    if (g_act || is_hovered(ui, HIT_VIEW_GRID, 0, 0))
        cr_fill_rounded(cr, rx, ctl_y, 28, 28, t->inner_radius, t->surface_hover);
    if (l_act || is_hovered(ui, HIT_VIEW_LIST, 0, 0))
        cr_fill_rounded(cr, rx + 30, ctl_y, 28, 28, t->inner_radius, t->surface_hover);
    cr_draw_glyph(cr, GLYPH_GRID, rx + 14, ctl_y + 14, 12.5, g_act ? t->fg_bright : t->muted);
    cr_draw_glyph(cr, GLYPH_LIST, rx + 44, ctl_y + 14, 12.5, l_act ? t->fg_bright : t->muted);

    /* Sort picker trigger (hidden on Recent which is always Recent-sorted) */
    if (ui->cur.kind != VIEW_RECENT) {
        rx -= (116.0 + 10.0);
        hit_add(ui, HIT_SORT_TRIGGER, rx, ctl_y, 116, 28, 0, 0, CURSOR_POINTER);
        draw_picker_trigger(ui, cr, rx, ctl_y, 116, 28, sort_label(ui->st->config.sort_mode),
                            is_hovered(ui, HIT_SORT_TRIGGER, 0, 0), ui->picker == PICKER_SORT, false);
    }

    if (ui->cur.kind == VIEW_NONSTEAM) {
        rx -= (112.0 + 10.0);
        hit_add(ui, HIT_NAV_ADD_NONSTEAM, rx, ctl_y, 112, 28, 0, 0, CURSOR_POINTER);
        draw_button(ui, cr, rx, ctl_y, 112, 28, "Add Game", GLYPH_PLUS, true, true, false,
                    is_hovered(ui, HIT_NAV_ADD_NONSTEAM, 0, 0), false);
    }

    cr_hline(cr, mx, mx + mw, my + hdr_h - 0.5, t->border);

    double body_y = my + hdr_h;
    double body_h = mh - hdr_h;

    if (ui->filtered_count == 0) {
        ui->main_max_scroll = 0.0;
        const char *empty_msg = ui->te_filter.len > 0
                                    ? "No games match your filter"
                                    : (ui->cur.kind == VIEW_NONSTEAM
                                           ? "No Non-Steam games yet — click Add Game to run .exe or Linux binaries via Proton"
                                           : "No games in this view");
        cr_draw_text(ui->r, cr, mx + 24.0, body_y + 44.0, mw - 48.0, 12.5, false, t->dim, ALIGN_CENTER, empty_msg);
        return;
    }

    cairo_save(cr);
    cairo_rectangle(cr, mx, body_y, mw, body_h);
    cairo_clip(cr);

    if (!ui->st->config.list_view) {
        /* 2:3 Poster Grid */
        double pad = 24.0, gap_x = 18.0, gap_y = 22.0;
        double inner_w = mw - pad * 2.0;
        int cols = (int)floor((inner_w + gap_x) / (150.0 + gap_x));
        if (cols < 2) cols = 2;
        if (cols > 7) cols = 7;
        double card_w = floor((inner_w - gap_x * (cols - 1)) / cols);
        if (card_w > 186.0) card_w = 186.0;
        double poster_h = floor(card_w * 1.5);
        double text_h = 38.0;
        double cell_h = poster_h + text_h;

        size_t rows = (ui->filtered_count + (size_t)cols - 1) / (size_t)cols;
        double total_h = pad + (double)rows * (cell_h + gap_y) + 8.0;
        ui->main_max_scroll = total_h > body_h ? (total_h - body_h) : 0.0;
        if (ui->main_scroll > ui->main_max_scroll) ui->main_scroll = ui->main_max_scroll;
        if (ui->main_scroll < 0.0) ui->main_scroll = 0.0;

        int pw = (int)lround(card_w * ui->scale);
        int ph = (int)lround(poster_h * ui->scale);

        for (size_t i = 0; i < ui->filtered_count; i++) {
            size_t row = i / (size_t)cols;
            size_t col = i % (size_t)cols;
            double cx = mx + pad + (double)col * (card_w + gap_x);
            double cy = body_y + pad + (double)row * (cell_h + gap_y) - ui->main_scroll;
            if (cy + cell_h < body_y - 20.0 || cy > body_y + body_h + 20.0) continue;

            const Game *g = &ui->st->games[ui->filtered[i]];
            hit_add(ui, HIT_GAME_OPEN, cx, cy, card_w, cell_h, g->appid, (int)i, CURSOR_POINTER);
            bool card_hov = is_hovered_xy(ui, cx, cy, card_w, cell_h);

            cairo_surface_t *cov = fetch_cover(ui, g->cover_path, pw, ph);
            cairo_save(cr);
            if (!g->is_installed && ui->cur.kind == VIEW_ALL && !card_hov) {
                /* Slightly calm uninstalled posters in All Games for immediate hierarchy */
                cr_draw_poster(ui->r, cr, cov, cx, cy, card_w, poster_h, 6.0, ui->scale, g->name);
                cr_fill_rounded(cr, cx, cy, card_w, poster_h, 6.0, (Color){0.035, 0.035, 0.043, 0.30});
            } else {
                cr_draw_poster(ui->r, cr, cov, cx, cy, card_w, poster_h, 6.0, ui->scale, g->name);
            }
            cairo_restore(cr);

            if (card_hov) {
                cr_stroke_rounded(cr, cx, cy, card_w, poster_h, 6.0, 1.25, t->border_hover);
            }

            /* Top-right status dot (only when relevant) */
            if (g->is_running || g->is_downloading) {
                cr_set_color(cr, t->bg);
                cairo_arc(cr, cx + card_w - 11.0, cy + 11.0, 6.0, 0, 2 * M_PI);
                cairo_fill(cr);
                cr_set_color(cr, t->accent);
                cairo_arc(cr, cx + card_w - 11.0, cy + 11.0, 3.8, 0, 2 * M_PI);
                cairo_fill(cr);
            } else if (g->is_installed && ui->cur.kind != VIEW_INSTALLED) {
                cr_set_color(cr, t->bg);
                cairo_arc(cr, cx + card_w - 11.0, cy + 11.0, 5.2, 0, 2 * M_PI);
                cairo_fill(cr);
                cr_set_color(cr, t->fg);
                cairo_arc(cr, cx + card_w - 11.0, cy + 11.0, 2.8, 0, 2 * M_PI);
                cairo_fill(cr);
            }

            /* Hover quick-launch pill bottom-right of poster */
            if (card_hov && g->is_installed) {
                double px = cx + card_w - 38.0;
                double py = cy + poster_h - 38.0;
                hit_add(ui, HIT_GAME_PLAY, px, py, 30, 30, g->appid, (int)i, CURSOR_POINTER);
                bool phov = is_hovered(ui, HIT_GAME_PLAY, g->appid, (int)i);
                cr_fill_rounded(cr, px, py, 30, 30, 15.0, phov ? t->surface_hover : t->surface);
                cr_stroke_rounded(cr, px, py, 30, 30, 15.0, 1.0, phov ? t->fg_bright : t->border_strong);
                cr_draw_glyph(cr, g->is_running ? GLYPH_STOP : GLYPH_PLAY, px + 15.5, py + 15.0, 11.0,
                              g->is_running ? t->accent : t->fg_bright);
            }

            /* Title + single concise metadata line */
            cr_draw_text(ui->r, cr, cx + 1.0, cy + poster_h + 7.0, card_w - 2.0, 12.0, false,
                         card_hov ? t->fg_bright : t->fg, ALIGN_LEFT, g->name);

            char sub[64];
            if (g->is_running) {
                snprintf(sub, sizeof(sub), "Playing");
            } else if (g->is_downloading) {
                int pct = g->bytes_to_download > 0
                              ? (int)(g->bytes_downloaded * 100ULL / g->bytes_to_download)
                              : 0;
                snprintf(sub, sizeof(sub), "Downloading %d%%", pct);
            } else if (g->playtime_min > 0 && g->size_on_disk > 0) {
                char pt[24], sz[24];
                fmt_playtime(g->playtime_min, pt, sizeof(pt));
                fmt_bytes(g->size_on_disk, sz, sizeof(sz));
                snprintf(sub, sizeof(sub), "%s · %s", pt, sz);
            } else if (g->playtime_min > 0) {
                fmt_playtime(g->playtime_min, sub, sizeof(sub));
            } else if (g->is_installed && g->size_on_disk > 0) {
                fmt_bytes(g->size_on_disk, sub, sizeof(sub));
            } else if (g->is_nonsteam) {
                snprintf(sub, sizeof(sub), "%s", g->is_linux_native ? "Native" : "Proton");
            } else {
                snprintf(sub, sizeof(sub), "%s", g->is_installed ? "Installed" : "Not installed");
            }
            cr_draw_text(ui->r, cr, cx + 1.0, cy + poster_h + 24.0, card_w - 2.0, 10.5, false,
                         (g->is_running || g->is_downloading) ? t->accent : t->muted, ALIGN_LEFT, sub);
        }
    } else {
        /* Compact Hairline Table List View */
        double col_hdr_h = 30.0;
        double row_h = 48.0;
        double pad = 20.0;
        double total_h = col_hdr_h + (double)ui->filtered_count * row_h + 16.0;
        ui->main_max_scroll = total_h > body_h ? (total_h - body_h) : 0.0;
        if (ui->main_scroll > ui->main_max_scroll) ui->main_scroll = ui->main_max_scroll;
        if (ui->main_scroll < 0.0) ui->main_scroll = 0.0;

        /* Sticky table column headers */
        cr_set_color(cr, t->bg);
        cairo_rectangle(cr, mx, body_y, mw, col_hdr_h);
        cairo_fill(cr);
        cr_hline(cr, mx + pad, mx + mw - pad, body_y + col_hdr_h - 0.5, t->border);

        double c_act = mx + mw - pad - 62.0;
        double c_sz  = c_act - 90.0;
        double c_lp  = c_sz - 122.0;
        double c_pt  = c_lp - 104.0;
        double c_rt  = c_pt - 86.0;
        double c_tit = mx + pad + 38.0;

        double hdr_mid = body_y + col_hdr_h * 0.5;
        cr_draw_text_mid(ui->r, cr, c_tit, hdr_mid, c_rt - c_tit - 12, 10.5, false, t->muted, ALIGN_LEFT, "Title");
        cr_draw_text_mid(ui->r, cr, c_rt, hdr_mid, 74, 10.5, false, t->muted, ALIGN_LEFT, "Runtime");
        cr_draw_text_mid(ui->r, cr, c_pt, hdr_mid, 90, 10.5, false, t->muted, ALIGN_RIGHT, "Playtime");
        cr_draw_text_mid(ui->r, cr, c_lp, hdr_mid, 108, 10.5, false, t->muted, ALIGN_RIGHT, "Last Played");
        cr_draw_text_mid(ui->r, cr, c_sz, hdr_mid, 78, 10.5, false, t->muted, ALIGN_RIGHT, "Size");

        cairo_save(cr);
        cairo_rectangle(cr, mx, body_y + col_hdr_h, mw, body_h - col_hdr_h);
        cairo_clip(cr);

        int tw = (int)lround(24.0 * ui->scale);
        int th = (int)lround(36.0 * ui->scale);

        for (size_t i = 0; i < ui->filtered_count; i++) {
            double ry = body_y + col_hdr_h + (double)i * row_h - ui->main_scroll;
            if (ry + row_h < body_y + col_hdr_h - 10.0 || ry > body_y + body_h + 10.0) continue;

            const Game *g = &ui->st->games[ui->filtered[i]];
            hit_add(ui, HIT_GAME_OPEN, mx + pad - 6, ry + 2, mw - pad * 2 + 12, row_h - 4,
                    g->appid, (int)i, CURSOR_POINTER);
            bool rhov = is_hovered_xy(ui, mx + pad - 6, ry + 2, mw - pad * 2 + 12, row_h - 4);
            if (rhov) cr_fill_rounded(cr, mx + pad - 6, ry + 2, mw - pad * 2 + 12, row_h - 4, 6, t->surface_hover);

            cairo_surface_t *cov = fetch_cover(ui, g->cover_path, tw, th);
            cr_draw_poster(ui->r, cr, cov, mx + pad, ry + 6.0, 24.0, 36.0, 3.0, ui->scale, g->name);

            double rmid = ry + row_h * 0.5;
            cr_draw_text(ui->r, cr, c_tit, ry + 8.0, c_rt - c_tit - 16, 12.5, false,
                         g->is_running ? t->accent : (rhov ? t->fg_bright : t->fg), ALIGN_LEFT, g->name);
            cr_draw_text(ui->r, cr, c_tit, ry + 26.0, c_rt - c_tit - 16, 10.5, false, t->muted, ALIGN_LEFT,
                         g->developer[0] ? g->developer : (g->is_nonsteam ? "Non-Steam" : "Steam"));

            const char *rt_str = g->is_nonsteam ? (g->is_linux_native ? "Native" : "Proton")
                                                : (g->is_linux_native ? "Linux" : "Proton");
            cr_draw_text_mid(ui->r, cr, c_rt, rmid, 74, 11.0, false, t->muted, ALIGN_LEFT, rt_str);

            char pts[24], lps[24], szs[24];
            fmt_playtime(g->playtime_min, pts, sizeof(pts));
            fmt_last_played(g->last_played, lps, sizeof(lps));
            if (g->size_on_disk > 0) fmt_bytes(g->size_on_disk, szs, sizeof(szs));
            else safe_copy(szs, sizeof(szs), g->is_installed ? "—" : "Not inst.");

            cr_draw_text_mid(ui->r, cr, c_pt, rmid, 90, 11.0, false, t->fg, ALIGN_RIGHT, pts);
            cr_draw_text_mid(ui->r, cr, c_lp, rmid, 108, 11.0, false, t->muted, ALIGN_RIGHT, lps);
            cr_draw_text_mid(ui->r, cr, c_sz, rmid, 78, 11.0, false, t->muted, ALIGN_RIGHT, szs);

            /* Quick action buttons: Fav + Play */
            hit_add(ui, HIT_GAME_FAV, c_act + 6, ry + 11, 24, 24, g->appid, (int)i, CURSOR_POINTER);
            bool fhov = is_hovered(ui, HIT_GAME_FAV, g->appid, (int)i);
            cr_draw_glyph(cr, g->is_favorite ? GLYPH_HEART_FILLED : GLYPH_HEART,
                          c_act + 18, ry + 23, 12.0,
                          g->is_favorite ? t->accent : (fhov ? t->fg_bright : t->dim));

            if (g->is_installed) {
                hit_add(ui, HIT_GAME_PLAY, c_act + 34, ry + 11, 26, 26, g->appid, (int)i, CURSOR_POINTER);
                bool phov = is_hovered(ui, HIT_GAME_PLAY, g->appid, (int)i);
                if (phov) cr_fill_rounded(cr, c_act + 34, ry + 11, 26, 26, 5, t->surface);
                cr_draw_glyph(cr, g->is_running ? GLYPH_STOP : GLYPH_PLAY,
                              c_act + 47, ry + 24, 11.0, g->is_running ? t->accent : (phov ? t->fg_bright : t->muted));
            }
        }
        cairo_restore(cr);
    }

    cairo_restore(cr);
}

/* ---------- Game Detail View ---------- */

static void draw_setting_row_label(UiApp *ui, cairo_t *cr, double x, double y, double max_w,
                                   const char *title, const char *sub) {
    Theme *t = &ui->r->theme;
    cr_draw_text(ui->r, cr, x, y, max_w, 12.0, false, t->fg, ALIGN_LEFT, title);
    if (sub && *sub) {
        cr_draw_text(ui->r, cr, x, y + 17.0, max_w, 10.5, false, t->muted, ALIGN_LEFT, sub);
    }
}

static void draw_detail_view(UiApp *ui, cairo_t *cr, double mx, double my, double mw, double mh) {
    Theme *t = &ui->r->theme;
    load_detail_if_needed(ui);
    Game *g = steam_find_game(ui->st, ui->cur.appid);
    if (!g) {
        cr_draw_text(ui->r, cr, mx + 32, my + 44, mw - 64, 13.0, false, t->dim, ALIGN_LEFT, "Game not found");
        return;
    }

    cairo_save(cr);
    cairo_rectangle(cr, mx, my, mw, mh);
    cairo_clip(cr);

    double pad = 32.0;
    double cw = mw - pad * 2.0;
    double y = my + 28.0 - ui->main_scroll;
    double start_y = y;

    /* Hero: 136x204 2:3 poster directly on #09090b */
    double post_w = 136.0, post_h = 204.0;
    int pw = (int)lround(post_w * ui->scale);
    int ph = (int)lround(post_h * ui->scale);
    cairo_surface_t *cov = fetch_cover(ui, g->cover_path, pw, ph);
    cr_draw_poster(ui->r, cr, cov, mx + pad, y, post_w, post_h, 6.0, ui->scale, g->name);

    /* Responsive Swiss telemetry column on right when wide (>= 860px content) */
    bool wide_hero = (mw >= 860.0);
    double stats_col_w = wide_hero ? 228.0 : 0.0;

    double ix = mx + pad + post_w + 26.0;
    double iw = mx + mw - pad - ix - (wide_hero ? (stats_col_w + 28.0) : 0.0);
    if (iw < 240.0) { wide_hero = false; stats_col_w = 0.0; iw = mx + mw - pad - ix; }

    /* Title + Favorite heart */
    cr_draw_text(ui->r, cr, ix, y + 4.0, iw - 38.0, 22.0, true, t->fg_bright, ALIGN_LEFT, g->name);
    double title_w = cr_text_width(ui->r, cr, 22.0, true, g->name);
    double hx = ix + (title_w < iw - 38.0 ? title_w : iw - 38.0) + 12.0;
    hit_add(ui, HIT_DETAIL_FAV, hx, y + 4.0, 28, 28, g->appid, 0, CURSOR_POINTER);
    bool hfav = is_hovered(ui, HIT_DETAIL_FAV, g->appid, 0);
    if (hfav) cr_fill_rounded(cr, hx, y + 4.0, 28, 28, 5, t->surface_hover);
    cr_draw_glyph(cr, g->is_favorite ? GLYPH_HEART_FILLED : GLYPH_HEART,
                  hx + 14, y + 18, 14.0, g->is_favorite ? t->accent : (hfav ? t->fg_bright : t->muted));

    /* Origin line: Developer · Collection (zero AppID, zero ambiguous runtime text) */
    double sub_y = y + 38.0;
    double sx_sub = ix;
    const char *dev = g->developer[0] ? g->developer : (g->is_nonsteam ? "Non-Steam" : "Steam");
    double dev_w = cr_text_width(ui->r, cr, 12.0, false, dev);
    if (dev_w > iw * 0.65) dev_w = iw * 0.65;
    cr_draw_text(ui->r, cr, sx_sub, sub_y, dev_w + 4.0, 12.0, false, t->muted, ALIGN_LEFT, dev);
    sx_sub += dev_w;

    /* Show up to 2 assigned collections inline as quiet clickable links */
    int cols_shown = 0;
    for (size_t ci = 0; ci < ui->st->col_count && cols_shown < 2; ci++) {
        if (!steam_game_in_collection(&ui->st->collections[ci], g->appid)) continue;
        const char *cname = ui->st->collections[ci].name;
        double cw_col = cr_text_width(ui->r, cr, 12.0, false, cname);
        if (sx_sub + 18.0 + cw_col > ix + iw) break;
        cr_draw_text(ui->r, cr, sx_sub + 6.0, sub_y, 12.0, 12.0, false, t->dim, ALIGN_LEFT, "·");
        sx_sub += 18.0;
        hit_add(ui, HIT_DETAIL_COL_LINK, sx_sub - 4.0, sub_y - 3.0, cw_col + 8.0, 22.0, 0, (int)ci, CURSOR_POINTER);
        bool hc = is_hovered(ui, HIT_DETAIL_COL_LINK, 0, (int)ci);
        cr_draw_text(ui->r, cr, sx_sub, sub_y, cw_col + 4.0, 12.0, false, hc ? t->fg_bright : t->muted, ALIGN_LEFT, cname);
        sx_sub += cw_col;
        cols_shown++;
    }

    /* Personal facts (Playtime, Last played, Disk) */
    char pt[32], lp[32], sz[32];
    fmt_playtime(g->playtime_min, pt, sizeof(pt));
    fmt_last_played(g->last_played, lp, sizeof(lp));
    if (g->size_on_disk > 0) fmt_bytes(g->size_on_disk, sz, sizeof(sz));
    else safe_copy(sz, sizeof(sz), g->is_installed ? "Installed" : "Not installed");

    if (wide_hero) {
        /* Right-aligned Swiss telemetry column anchored to page right spine */
        double rx1 = mx + mw - pad;
        double rx0 = rx1 - stats_col_w;
        double ty = y + 10.0;
        struct { const char *k; const char *v; } rows[3] = {
            { "Playtime",    g->playtime_min > 0 ? pt : "Unplayed" },
            { "Last played", g->last_played > 0 ? lp : "Never" },
            { "On disk",     sz },
        };
        for (int i = 0; i < 3; i++) {
            cr_draw_text_mid(ui->r, cr, rx0, ty + 12.0, 108.0, 11.5, false, t->muted, ALIGN_LEFT, rows[i].k);
            cr_draw_text_mid(ui->r, cr, rx0 + 108.0, ty + 12.0, stats_col_w - 108.0, 11.5, false,
                             t->fg, ALIGN_RIGHT, rows[i].v);
            ty += 28.0;
        }
    } else {
        char stats[160];
        if (g->playtime_min > 0 && g->last_played > 0)
            snprintf(stats, sizeof(stats), "%s  ·  Last played %s  ·  %s", pt, lp, sz);
        else if (g->playtime_min > 0)
            snprintf(stats, sizeof(stats), "%s  ·  %s", pt, sz);
        else
            snprintf(stats, sizeof(stats), "%s", sz);
        cr_draw_text(ui->r, cr, ix, y + 66.0, iw, 12.0, false, t->fg, ALIGN_LEFT, stats);
    }

    /* Conditional live state (running / downloading) */
    double live_y = wide_hero ? (y + 74.0) : (y + 98.0);
    if (g->is_running) {
        cr_set_color(cr, t->accent);
        cairo_arc(cr, ix + 5.0, live_y + 7.0, 3.5, 0, 2 * M_PI);
        cairo_fill(cr);
        cr_draw_text(ui->r, cr, ix + 15.0, live_y, iw - 15.0, 11.5, false, t->accent, ALIGN_LEFT,
                     ui->st->running_direct_appid == g->appid
                         ? "Running directly"
                         : (g->auto_close_steam ? "Running via Steam Silent · auto-close armed"
                                                : "Running via Steam Silent"));
    } else if (g->is_downloading) {
        double pct = g->bytes_to_download > 0 ? (double)g->bytes_downloaded / (double)g->bytes_to_download : 0.0;
        if (pct > 1.0) pct = 1.0;
        double bw_dl = iw > 300.0 ? 300.0 : iw;
        cr_fill_rounded(cr, ix, live_y + 6.0, bw_dl, 3.0, 1.5, t->border);
        cr_fill_rounded(cr, ix, live_y + 6.0, bw_dl * pct, 3.0, 1.5, t->accent);
    }

    /* Action Row (baseline-aligned with poster bottom: 1 primary + 2 quiet bare actions) */
    double by = y + post_h - 36.0;
    double bx = ix;

    const char *plbl = g->is_running ? "Stop" : (g->is_installed ? "Play" : "Install");
    VecGlyph picon = g->is_running ? GLYPH_STOP : (g->is_installed ? GLYPH_PLAY : GLYPH_DOWNLOAD);
    double pw_btn = g->is_installed ? 104.0 : 114.0;
    hit_add(ui, HIT_DETAIL_PRIMARY, bx, by, pw_btn, 36, g->appid, 0, CURSOR_POINTER);
    draw_button(ui, cr, bx, by, pw_btn, 36, plbl, picon, true, true, g->is_running,
                is_hovered(ui, HIT_DETAIL_PRIMARY, g->appid, 0), false);
    bx += pw_btn + 12.0;

    if (!g->is_nonsteam) {
        hit_add(ui, HIT_DETAIL_STORE, bx, by, 86, 36, g->appid, 0, CURSOR_POINTER);
        draw_quiet_button(ui, cr, bx, by, 86, 36, "Store", GLYPH_STORE, true, false,
                          is_hovered(ui, HIT_DETAIL_STORE, g->appid, 0), false);
        bx += 92.0;
    }

    hit_add(ui, HIT_DETAIL_PROPS, bx, by, 118, 36, g->appid, 0, CURSOR_POINTER);
    draw_quiet_button(ui, cr, bx, by, 118, 36, "Properties", GLYPH_GEAR, true,
                      ui->modal == MODAL_GAME_PROPS,
                      is_hovered(ui, HIT_DETAIL_PROPS, g->appid, 0), false);

    y += post_h + 26.0;
    cr_hline(cr, mx, mx + mw, y + 0.5, t->border);
    y += 22.0;

    /* Primary Content Plane below hairline */
    if (!g->is_nonsteam) {
        /* Achievements header: Title + All/Unlocked/Locked filter tabs + right count */
        double ax = mx + pad;
        cr_draw_text_mid(ui->r, cr, ax, y + 12.0, 110.0, 12.5, true, t->fg, ALIGN_LEFT, "Achievements");

        if (ui->detail.ach_total > 0) {
            const char *atabs[3] = { "All", "Unlocked", "Locked" };
            double tx = ax + 112.0;
            for (int ti = 0; ti < 3; ti++) {
                double tw = cr_text_width(ui->r, cr, 11.5, ui->ach_filter == ti, atabs[ti]) + 18.0;
                hit_add(ui, HIT_DETAIL_ACH_TAB, tx, y, tw, 24.0, (uint32_t)ti, ti, CURSOR_POINTER);
                bool act = (ui->ach_filter == ti);
                bool hov = is_hovered(ui, HIT_DETAIL_ACH_TAB, (uint32_t)ti, ti);
                if (act || hov) cr_fill_rounded(cr, tx, y, tw, 24.0, 5.0, t->surface_hover);
                cr_draw_text_mid(ui->r, cr, tx, y + 12.0, tw, 11.5, act,
                                 act ? t->fg_bright : (hov ? t->fg : t->muted), ALIGN_CENTER, atabs[ti]);
                tx += tw + 4.0;
            }

            double pct = (double)ui->detail.ach_unlocked / (double)ui->detail.ach_total;
            if (pct > 1.0) pct = 1.0;
            char asum[64];
            snprintf(asum, sizeof(asum), "%d / %d  ·  %.1f%%",
                     ui->detail.ach_unlocked, ui->detail.ach_total, pct * 100.0);
            cr_draw_text_mid(ui->r, cr, mx + mw - pad - 180.0, y + 12.0, 180.0, 11.5, false,
                             t->muted, ALIGN_RIGHT, asum);
            y += 32.0;

            /* 2px Void Rose completion track */
            cr_fill_rounded(cr, ax, y, cw, 2.0, 1.0, t->border);
            if (pct > 0.0) {
                double fw = cw * pct;
                if (fw < 4.0) fw = 4.0;
                cr_fill_rounded(cr, ax, y, fw, 2.0, 1.0, t->accent);
            }
            y += 14.0;
        } else {
            y += 32.0;
        }

        if (ui->detail.ach_count == 0) {
            cr_draw_text(ui->r, cr, ax, y, cw, 12.0, false, t->muted, ALIGN_LEFT,
                         "No local achievement data");
            y += 32.0;
        } else {
            size_t shown = 0;
            for (size_t i = 0; i < ui->detail.ach_count; i++) {
                const Achievement *a = &ui->detail.achs[i];
                if (ui->ach_filter == 1 && !a->achieved) continue;
                if (ui->ach_filter == 2 && a->achieved) continue;
                shown++;
                if (y + 52.0 > my && y < my + mh + 24.0) {
                    cr_draw_glyph(cr, a->achieved ? GLYPH_CHECK : GLYPH_TROPHY,
                                  ax + 8.0, y + 23.0, 13.0, a->achieved ? t->accent : t->dim);
                    cr_draw_text(ui->r, cr, ax + 30.0, y + 8.0, cw - 102.0, 12.5, a->achieved,
                                 a->achieved ? t->fg_bright : t->fg, ALIGN_LEFT, a->name);
                    if (a->desc[0]) {
                        cr_draw_text(ui->r, cr, ax + 30.0, y + 26.0, cw - 102.0, 11.0, false,
                                     a->achieved ? t->muted : t->dim, ALIGN_LEFT, a->desc);
                    }
                    if (a->global_pct > 0.0f) {
                        char gp[24];
                        snprintf(gp, sizeof(gp), "%.1f%%", a->global_pct);
                        cr_draw_text_mid(ui->r, cr, mx + mw - pad - 64.0, y + 24.0, 64.0, 11.0, false,
                                         a->achieved ? t->muted : t->dim, ALIGN_RIGHT, gp);
                    }
                    cr_hline(cr, ax, mx + mw - pad, y + 51.5, (Color){0.11, 0.11, 0.13, 1.0});
                }
                y += 52.0;
            }
            if (shown == 0) {
                cr_draw_text(ui->r, cr, ax, y + 8.0, cw, 12.0, false, t->muted, ALIGN_LEFT,
                             ui->ach_filter == 1 ? "No unlocked achievements yet" : "All achievements unlocked");
                y += 36.0;
            }
        }
    } else {
        /* Non-Steam game: concise local runtime summary */
        double ax = mx + pad;
        double lw_k = 128.0;
        char pdisp[160], exeshort[PATH_MAX];
        format_proton_display(ui->st, g->proton_name, pdisp, sizeof(pdisp));
        format_short_steam_path(g->nonsteam_exe, exeshort, sizeof(exeshort));

        cr_draw_text_mid(ui->r, cr, ax, y + 13.0, lw_k, 11.5, false, t->muted, ALIGN_LEFT, "Executable");
        cr_draw_text_mid(ui->r, cr, ax + lw_k, y + 13.0, cw - lw_k, 11.5, false, t->fg, ALIGN_LEFT, exeshort);
        y += 30.0;

        cr_draw_text_mid(ui->r, cr, ax, y + 13.0, lw_k, 11.5, false, t->muted, ALIGN_LEFT, "Runtime");
        cr_draw_text_mid(ui->r, cr, ax + lw_k, y + 13.0, cw - lw_k, 11.5, false, t->fg, ALIGN_LEFT, pdisp);
        y += 30.0;

        char wbuf[96] = "None";
        size_t wp = 0;
        if (g->use_gamemode) wp += (size_t)snprintf(wbuf + wp, sizeof(wbuf) - wp, "%sGameMode", wp ? " · " : "");
        if (g->use_mangohud) wp += (size_t)snprintf(wbuf + wp, sizeof(wbuf) - wp, "%sMangoHud", wp ? " · " : "");
        if (g->use_gamescope) snprintf(wbuf + wp, sizeof(wbuf) - wp, "%sGamescope", wp ? " · " : "");
        cr_draw_text_mid(ui->r, cr, ax, y + 13.0, lw_k, 11.5, false, t->muted, ALIGN_LEFT, "Wrappers");
        cr_draw_text_mid(ui->r, cr, ax + lw_k, y + 13.0, cw - lw_k, 11.5, false, t->fg, ALIGN_LEFT, wbuf);
        y += 36.0;
    }

    double total_h = (y - start_y) + 40.0;
    ui->main_max_scroll = total_h > mh ? (total_h - mh) : 0.0;
    if (ui->main_scroll > ui->main_max_scroll) ui->main_scroll = ui->main_max_scroll;
    if (ui->main_scroll < 0.0) ui->main_scroll = 0.0;

    cairo_restore(cr);
}

/* ---------- Downloads View ---------- */

static void draw_downloads_view(UiApp *ui, cairo_t *cr, double mx, double my, double mw, double mh) {
    (void)mh;
    Theme *t = &ui->r->theme;
    double pad = 28.0;
    double hdr_h = 48.0;

    cr_draw_text_mid(ui->r, cr, mx + pad, my + hdr_h * 0.5, 220.0, 16.0, true, t->fg_bright, ALIGN_LEFT, "Downloads");

    double rx = mx + mw - pad;
    if (ui->st->steam_running) {
        rx -= 138.0;
        hit_add(ui, HIT_DL_SHUTDOWN_STEAM, rx, my + 10, 138, 28, 0, 0, CURSOR_POINTER);
        draw_button(ui, cr, rx, my + 10, 138, 28, "Shutdown Steam", GLYPH_POWER, true, false, true,
                    is_hovered(ui, HIT_DL_SHUTDOWN_STEAM, 0, 0), false);
        rx -= 10.0;
    }
    rx -= 154.0;
    hit_add(ui, HIT_DL_OPEN_STEAM, rx, my + 10, 154, 28, 0, 0, CURSOR_POINTER);
    draw_button(ui, cr, rx, my + 10, 154, 28, "Steam Downloads", GLYPH_EXTERNAL, true, false, false,
                is_hovered(ui, HIT_DL_OPEN_STEAM, 0, 0), false);

    cr_hline(cr, mx, mx + mw, my + hdr_h - 0.5, t->border);

    double y = my + hdr_h + 22.0;
    double cw = mw - pad * 2.0;
    int active = 0, updates = 0;

    for (size_t i = 0; i < ui->st->game_count; i++) {
        const Game *g = &ui->st->games[i];
        if (g->is_downloading) active++;
        else if (g->update_required) updates++;
    }

    if (active == 0 && updates == 0) {
        const char *st_msg = ui->st->steam_running
                                 ? "No active downloads — Steam is running idle in the background"
                                 : "No active downloads — Steam is closed (0 MiB RAM)";
        cr_draw_text(ui->r, cr, mx + pad, y, cw, 13.0, false, t->fg, ALIGN_LEFT, st_msg);
        y += 22.0;
        cr_draw_text(ui->r, cr, mx + pad, y, cw, 11.0, false, t->muted, ALIGN_LEFT,
                     "Install or update any title from its game page; wlplay tracks live progress from appmanifest files.");
        ui->main_max_scroll = 0.0;
        return;
    }

    if (active > 0) {
        cr_draw_text(ui->r, cr, mx + pad, y, cw, 10.5, false, t->dim, ALIGN_LEFT, "Active");
        y += 22.0;
        for (size_t i = 0; i < ui->st->game_count; i++) {
            const Game *g = &ui->st->games[i];
            if (!g->is_downloading) continue;
            double pct = g->bytes_to_download > 0
                             ? (double)g->bytes_downloaded / (double)g->bytes_to_download
                             : 0.0;
            if (pct > 1.0) pct = 1.0;

            cr_draw_text(ui->r, cr, mx + pad, y, cw - 200, 13.0, false, t->fg_bright, ALIGN_LEFT, g->name);
            char prog[96], bd[24], bt[24], sp[24];
            fmt_bytes(g->bytes_downloaded, bd, sizeof(bd));
            fmt_bytes(g->bytes_to_download, bt, sizeof(bt));
            if (g->dl_speed_bps > 1024.0) {
                fmt_bytes((uint64_t)g->dl_speed_bps, sp, sizeof(sp));
                snprintf(prog, sizeof(prog), "%s / %s · %s/s", bd, bt, sp);
            } else {
                snprintf(prog, sizeof(prog), "%s / %s", bd, bt);
            }
            cr_draw_text(ui->r, cr, mx + pad, y + 1.0, cw, 11.0, false, t->muted, ALIGN_RIGHT, prog);

            cr_fill_rounded(cr, mx + pad, y + 24.0, cw, 3.0, 1.5, t->border);
            cr_fill_rounded(cr, mx + pad, y + 24.0, cw * pct, 3.0, 1.5, t->accent);
            y += 46.0;
        }
    }

    if (updates > 0) {
        if (active > 0) { cr_hline(cr, mx + pad, mx + mw - pad, y + 0.5, t->border); y += 18.0; }
        cr_draw_text(ui->r, cr, mx + pad, y, cw, 10.5, false, t->dim, ALIGN_LEFT, "Updates Available");
        y += 22.0;
        for (size_t i = 0; i < ui->st->game_count; i++) {
            const Game *g = &ui->st->games[i];
            if (!g->update_required || g->is_downloading) continue;
            cr_draw_text(ui->r, cr, mx + pad, y + 6.0, cw - 130.0, 12.5, false, t->fg, ALIGN_LEFT, g->name);
            hit_add(ui, HIT_DL_UPDATE_GAME, mx + mw - pad - 110, y, 110, 28, g->appid, (int)i, CURSOR_POINTER);
            draw_button(ui, cr, mx + mw - pad - 110, y, 110, 28, "Update", GLYPH_DOWNLOAD, true, false, false,
                        is_hovered(ui, HIT_DL_UPDATE_GAME, g->appid, (int)i), false);
            y += 42.0;
        }
    }
    ui->main_max_scroll = 0.0;
}

/* ---------- User Profile View ---------- */

static const SteamState *g_prof_st = NULL;
static int cmp_most_played(const void *a, const void *b) {
    const Game *ga = &g_prof_st->games[*(const size_t *)a];
    const Game *gb = &g_prof_st->games[*(const size_t *)b];
    if (ga->playtime_min != gb->playtime_min) return ga->playtime_min > gb->playtime_min ? -1 : 1;
    return strcasecmp(ga->name, gb->name);
}

static void draw_profile_view(UiApp *ui, cairo_t *cr, double mx, double my, double mw, double mh) {
    Theme *t = &ui->r->theme;
    cairo_save(cr);
    cairo_rectangle(cr, mx, my, mw, mh);
    cairo_clip(cr);

    double pad = 28.0;
    double cw = mw - pad * 2.0;
    double y = my + 28.0 - ui->main_scroll;
    double start_y = y;

    /* Avatar + Identity */
    int av_px = (int)lround(72.0 * ui->scale);
    cairo_surface_t *av = fetch_cover(ui, ui->st->avatar_path, av_px, av_px);
    cr_draw_avatar(ui->r, cr, av, mx + pad + 36.0, y + 36.0, 36.0, ui->scale);

    double ix = mx + pad + 92.0;
    double iw = cw - 92.0;
    cr_draw_text(ui->r, cr, ix, y + 6.0, iw, 20.0, true, t->fg_bright, ALIGN_LEFT,
                 ui->st->persona_name[0] ? ui->st->persona_name : "Steam User");

    char sub[192];
    snprintf(sub, sizeof(sub), "%s · SteamID %s",
             ui->st->account_name[0] ? ui->st->account_name : "local",
             ui->st->steamid64[0] ? ui->st->steamid64 : "—");
    cr_draw_text(ui->r, cr, ix, y + 34.0, iw, 11.5, false, t->muted, ALIGN_LEFT, sub);

    int n_inst = 0, n_all = 0;
    uint64_t tot_disk = 0, tot_min = 0;
    for (size_t i = 0; i < ui->st->game_count; i++) {
        if (ui->st->games[i].is_hidden) continue;
        n_all++;
        if (ui->st->games[i].is_installed) { n_inst++; tot_disk += ui->st->games[i].size_on_disk; }
        tot_min += ui->st->games[i].playtime_min;
    }
    char dsz[32], tpt[32], stats[192];
    fmt_bytes(tot_disk, dsz, sizeof(dsz));
    fmt_playtime((uint32_t)tot_min, tpt, sizeof(tpt));
    snprintf(stats, sizeof(stats), "%d games  ·  %d installed (%s)  ·  %zu collections  ·  %s total",
             n_all, n_inst, dsz, ui->st->col_count, tpt);
    cr_draw_text(ui->r, cr, ix, y + 56.0, iw, 11.5, false, t->muted, ALIGN_LEFT, stats);

    y += 96.0;
    cr_hline(cr, mx + pad, mx + mw - pad, y + 0.5, t->border);
    y += 18.0;

    /* Most Played Games */
    cr_draw_text(ui->r, cr, mx + pad, y, cw, 10.5, false, t->muted, ALIGN_LEFT, "Most Played");
    y += 22.0;

    size_t *order = NULL;
    size_t ocnt = 0;
    if (ui->st->game_count > 0) {
        order = malloc(ui->st->game_count * sizeof(size_t));
        if (order) {
            for (size_t i = 0; i < ui->st->game_count; i++) {
                if (!ui->st->games[i].is_hidden && ui->st->games[i].playtime_min > 0)
                    order[ocnt++] = i;
            }
            if (ocnt > 1) {
                g_prof_st = ui->st;
                qsort(order, ocnt, sizeof(size_t), cmp_most_played);
            }
        }
    }

    size_t show = ocnt < 8 ? ocnt : 8;
    int tw = (int)lround(22.0 * ui->scale);
    int th = (int)lround(33.0 * ui->scale);
    for (size_t i = 0; i < show; i++) {
        const Game *g = &ui->st->games[order[i]];
        hit_add(ui, HIT_GAME_OPEN, mx + pad - 6, y, cw + 12, 42, g->appid, (int)i, CURSOR_POINTER);
        bool rh = is_hovered(ui, HIT_GAME_OPEN, g->appid, (int)i);
        if (rh) cr_fill_rounded(cr, mx + pad - 6, y, cw + 12, 42, 6, t->surface_hover);

        cairo_surface_t *cov = fetch_cover(ui, g->cover_path, tw, th);
        cr_draw_poster(ui->r, cr, cov, mx + pad, y + 4.5, 22, 33, 3, ui->scale, g->name);
        cr_draw_text_mid(ui->r, cr, mx + pad + 34, y + 21.0, cw - 240, 12.5, false,
                         rh ? t->fg_bright : t->fg, ALIGN_LEFT, g->name);

        char pt[24], lp[24];
        fmt_playtime(g->playtime_min, pt, sizeof(pt));
        fmt_last_played(g->last_played, lp, sizeof(lp));
        cr_draw_text_mid(ui->r, cr, mx + mw - pad - 206, y + 21.0, 96, 11.0, false, t->fg, ALIGN_RIGHT, pt);
        cr_draw_text_mid(ui->r, cr, mx + mw - pad - 98, y + 21.0, 98, 11.0, false, t->muted, ALIGN_RIGHT, lp);
        y += 44.0;
    }
    free(order);

    y += 12.0;
    cr_hline(cr, mx + pad, mx + mw - pad, y + 0.5, t->border);
    y += 18.0;

    /* Detected Runtimes & Wrappers */
    cr_draw_text(ui->r, cr, mx + pad, y, cw, 10.5, false, t->muted, ALIGN_LEFT, "Detected Runtimes & Wrappers");
    y += 24.0;

    draw_setting_row_label(ui, cr, mx + pad, y, cw - 120, "Steam Linux Runtime",
                           ui->st->runtime_v4_entry[0] ? ui->st->runtime_v4_entry : "Not installed");
    cr_draw_text(ui->r, cr, mx + mw - pad - 100, y + 8, 100, 11.0, false,
                 ui->st->runtime_v4_entry[0] ? t->fg : t->dim, ALIGN_RIGHT,
                 ui->st->runtime_v4_entry[0] ? "Ready" : "Missing");
    y += 42.0;

    for (size_t i = 0; i < ui->st->proton_count; i++) {
        draw_setting_row_label(ui, cr, mx + pad, y, cw - 120, ui->st->protons[i].name, ui->st->protons[i].dir);
        cr_draw_text(ui->r, cr, mx + mw - pad - 100, y + 8, 100, 11.0, false, t->muted, ALIGN_RIGHT,
                     ui->st->protons[i].is_custom ? "Custom" : "Steam");
        y += 42.0;
    }

    char wrap_line[128];
    snprintf(wrap_line, sizeof(wrap_line), "gamemoderun: %s  ·  mangohud: %s  ·  gamescope: %s",
             ui->st->has_gamemode ? "ready" : "missing",
             ui->st->has_mangohud ? "ready" : "missing",
             ui->st->has_gamescope ? "ready" : "missing");
    draw_setting_row_label(ui, cr, mx + pad, y, cw, "Performance Wrappers", wrap_line);
    y += 46.0;

    double total_h = (y - start_y) + 28.0;
    ui->main_max_scroll = total_h > mh ? (total_h - mh) : 0.0;
    if (ui->main_scroll > ui->main_max_scroll) ui->main_scroll = ui->main_max_scroll;
    if (ui->main_scroll < 0.0) ui->main_scroll = 0.0;

    cairo_restore(cr);
}

/* ---------- Store, Wishlist & Store Detail Views ---------- */

static const char *wl_sort_label(WishlistSort s) {
    switch (s) {
    case WL_SORT_ON_SALE:  return "On Sale";
    case WL_SORT_DISCOUNT: return "Discount %";
    case WL_SORT_PRICE:    return "Price";
    case WL_SORT_ADDED:    return "Added";
    case WL_SORT_NAME:     return "Name";
    }
    return "On Sale";
}

static void draw_store_poster_card(UiApp *ui, cairo_t *cr, const StoreItem *it,
                                   double cx, double cy, double card_w, double poster_h,
                                   int hit_idx, bool is_wishlist) {
    Theme *t = &ui->r->theme;
    double cell_h = poster_h + 44.0;
    bool owned = (!is_wishlist && steam_find_game(ui->st, it->appid) != NULL);
    bool wled = (!is_wishlist && !owned && store_is_wishlisted(ui->sc, it->appid));

    hit_add(ui, HIT_STORE_OPEN, cx, cy, card_w, cell_h, it->appid, hit_idx, CURSOR_POINTER);
    bool hov = is_hovered_xy(ui, cx, cy, card_w, cell_h);

    int pw = (int)lround(card_w * ui->scale);
    int ph = (int)lround(poster_h * ui->scale);
    cairo_surface_t *cov = fetch_cover(ui, it->cover_url, pw, ph);
    cr_draw_poster(ui->r, cr, cov, cx, cy, card_w, poster_h, 6.0, ui->scale, it->name);

    if (owned) {
        /* Subtly dim owned posters (0.58 opaque veil) while keeping crisp 1px border */
        cr_fill_rounded(cr, cx + 1.0, cy + 1.0, card_w - 2.0, poster_h - 2.0, 5.0,
                        (Color){t->bg.r, t->bg.g, t->bg.b, 0.58});
    }
    if (hov) cr_stroke_rounded(cr, cx, cy, card_w, poster_h, 6.0, 1.25, t->border_hover);

    if (hov && is_wishlist) {
        double bx = cx + card_w - 60.0;
        double by = cy + poster_h - 32.0;
        hit_add(ui, HIT_STORE_BUY_HELIUM, bx, by, 52, 24, it->appid, hit_idx, CURSOR_POINTER);
        bool bhov = is_hovered(ui, HIT_STORE_BUY_HELIUM, it->appid, hit_idx);
        cr_fill_rounded(cr, bx, by, 52, 24, 5.0, bhov ? t->surface_hover : t->bg);
        cr_stroke_rounded(cr, bx, by, 52, 24, 5.0, 1.0, bhov ? t->fg_bright : t->border_strong);
        cr_draw_text_mid(ui->r, cr, bx, by + 12.0, 52, 10.5, true, t->fg_bright, ALIGN_CENTER, "Buy");
    }

    /* Title line */
    cr_draw_text(ui->r, cr, cx + 1.0, cy + poster_h + 9.0, card_w - 2.0, 12.0, false,
                 owned ? t->muted : (hov ? t->fg_bright : t->fg), ALIGN_LEFT, it->name);

    /* Price / Owned line (pure inline metadata, zero stickers over artwork!) */
    double py = cy + poster_h + 27.0;
    if (owned) {
        cr_draw_text(ui->r, cr, cx + 1.0, py, card_w - 2.0, 11.0, false, t->muted, ALIGN_LEFT, "In Library");
        return;
    }

    double right_edge = cx + card_w - 1.0;
    if (wled) {
        cr_draw_glyph(cr, GLYPH_BOOKMARK, right_edge - 6.0, py + 6.5, 10.5,
                      it->discount_pct > 0 ? t->accent : t->muted);
        right_edge -= 16.0;
    }

    double px = cx + 1.0;
    if (it->discount_pct > 0) {
        char db[16];
        snprintf(db, sizeof(db), "-%d%%", it->discount_pct);
        double dw = cr_text_width(ui->r, cr, 11.0, true, db);
        cr_draw_text(ui->r, cr, px, py, dw + 4.0, 11.0, true, t->accent, ALIGN_LEFT, db);
        px += dw + 6.0;
    }
    const char *pstr = it->price_str[0] ? it->price_str : (it->is_free ? "Free" : "TBA");
    double p_avail = right_edge - px;
    if (p_avail > 16.0) {
        double pw_txt = cr_text_width(ui->r, cr, 11.0, false, pstr);
        cr_draw_text(ui->r, cr, px, py, p_avail, 11.0, false,
                     it->discount_pct > 0 ? t->fg : t->muted, ALIGN_LEFT, pstr);
        px += pw_txt + 6.0;
        if (it->discount_pct > 0 && it->orig_price_str[0]) {
            double ow = cr_text_width(ui->r, cr, 10.0, false, it->orig_price_str);
            if (px + ow <= right_edge) {
                cr_draw_text(ui->r, cr, px, py + 1.0, ow + 2.0, 10.0, false, t->dim, ALIGN_LEFT, it->orig_price_str);
                cr_hline(cr, px, px + ow, py + 7.5, t->dim);
            }
        }
    }
}

static void draw_store_card_grid(UiApp *ui, cairo_t *cr, double mx, double body_y, double mw, double body_h,
                                 const StoreItem *items, const size_t *order, size_t count,
                                 bool is_wishlist, bool loading_more) {
    Theme *t = &ui->r->theme;
    double pad = 32.0, gap_x = 18.0, gap_y = 26.0;
    double inner_w = mw - pad * 2.0;
    int cols = (int)floor((inner_w + gap_x) / (168.0 + gap_x));
    if (cols < 2) cols = 2;
    if (cols > 6) cols = 6;
    double card_w = floor((inner_w - gap_x * (cols - 1)) / cols);
    if (card_w > 204.0) card_w = 204.0;
    double poster_h = floor(card_w * 1.5);
    double cell_h = poster_h + 44.0;

    size_t rows = (count + (size_t)cols - 1) / (size_t)cols;
    double total_h = 24.0 + (double)rows * (cell_h + gap_y) + (loading_more ? 44.0 : 12.0);
    ui->main_max_scroll = total_h > body_h ? (total_h - body_h) : 0.0;
    if (ui->main_scroll > ui->main_max_scroll) ui->main_scroll = ui->main_max_scroll;
    if (ui->main_scroll < 0.0) ui->main_scroll = 0.0;

    for (size_t i = 0; i < count; i++) {
        size_t idx = order ? order[i] : i;
        size_t row = i / (size_t)cols;
        size_t col = i % (size_t)cols;
        double cx = mx + pad + (double)col * (card_w + gap_x);
        double cy = body_y + 24.0 + (double)row * (cell_h + gap_y) - ui->main_scroll;
        if (cy + cell_h < body_y - 20.0 || cy > body_y + body_h + 20.0) continue;
        draw_store_poster_card(ui, cr, &items[idx], cx, cy, card_w, poster_h, (int)i, is_wishlist);
    }

    if (loading_more) {
        double ly = body_y + 24.0 + (double)rows * (cell_h + gap_y) - ui->main_scroll;
        cr_draw_text(ui->r, cr, mx + pad, ly, inner_w, 11.5, false, t->muted, ALIGN_CENTER, "Loading more...");
    }
}

static bool appid_in_set(uint32_t id, const uint32_t *set, size_t n) {
    for (size_t i = 0; i < n; i++) if (set[i] == id) return true;
    return false;
}

static void draw_store_discover_body(UiApp *ui, cairo_t *cr, double mx, double body_y, double mw, double body_h) {
    Theme *t = &ui->r->theme;
    if (store_is_discover_loading(ui->sc) && !store_is_discover_loaded(ui->sc)) {
        ui->main_max_scroll = 0.0;
        cr_draw_text(ui->r, cr, mx + 32, body_y + 52, mw - 64, 12.5, false, t->muted, ALIGN_CENTER,
                     "Loading Steam Store...");
        return;
    }

    size_t raw_fc = 0;
    const StoreItem *raw_feat = store_get_discover_shelf(ui->sc, DISCOVER_FEATURED, &raw_fc);
    if (!raw_feat && !store_is_discover_loaded(ui->sc)) {
        ui->main_max_scroll = 0.0;
        cr_draw_text(ui->r, cr, mx + 32, body_y + 52, mw - 64, 12.5, false, t->muted, ALIGN_CENTER,
                     "Could not load Steam Store (press Refresh)");
        return;
    }

    cairo_save(cr);
    cairo_rectangle(cr, mx, body_y, mw, body_h);
    cairo_clip(cr);

    double pad = 32.0;
    double cw = mw - pad * 2.0;
    double y = body_y + 24.0 - ui->main_scroll;
    double start_y = y;

    /* ---- Tier 1: Big Focal Landscape Featured Cards (616x353) ---- */
    const StoreItem *feat_vis[24];
    size_t feat_vis_cnt = 0;
    for (size_t i = 0; i < raw_fc && feat_vis_cnt < 24; i++) {
        if (ui->store_hide_owned && steam_find_game(ui->st, raw_feat[i].appid) != NULL) continue;
        feat_vis[feat_vis_cnt++] = &raw_feat[i];
    }
    if (feat_vis_cnt == 0) {
        for (size_t i = 0; i < raw_fc && feat_vis_cnt < 12; i++) feat_vis[feat_vis_cnt++] = &raw_feat[i];
    }

    int feat_cols = (mw >= 940.0) ? 3 : 2;
    int total_pages = feat_vis_cnt > 0 ? (int)((feat_vis_cnt + (size_t)feat_cols - 1) / (size_t)feat_cols) : 1;
    if (total_pages > 4) total_pages = 4;
    ui->store_feat_pages = total_pages;
    if (ui->store_feat_page >= total_pages) ui->store_feat_page = 0;
    if (ui->store_feat_page < 0) ui->store_feat_page = 0;

    uint32_t shown_feat_ids[4] = {0};
    size_t shown_feat_cnt = 0;

    if (feat_vis_cnt > 0) {
        cr_draw_text_mid(ui->r, cr, mx + pad, y + 8.0, 160.0, 13.0, true, t->fg, ALIGN_LEFT, "Featured");

        if (total_pages > 1) {
            double px = mx + mw - pad;
            hit_add(ui, HIT_STORE_FEAT_NEXT, px - 22.0, y - 4.0, 22.0, 24.0, 0, 0, CURSOR_POINTER);
            bool hn = is_hovered(ui, HIT_STORE_FEAT_NEXT, 0, 0);
            if (hn) cr_fill_rounded(cr, px - 22.0, y - 4.0, 22.0, 24.0, 5.0, t->surface_hover);
            cr_draw_glyph(cr, GLYPH_FORWARD, px - 11.0, y + 8.0, 10.5, hn ? t->fg_bright : t->muted);

            char pg[24];
            snprintf(pg, sizeof(pg), "%d / %d", ui->store_feat_page + 1, total_pages);
            double pw_pg = cr_text_width(ui->r, cr, 11.5, false, pg) + 12.0;
            cr_draw_text_mid(ui->r, cr, px - 22.0 - pw_pg, y + 8.0, pw_pg, 11.5, false, t->muted, ALIGN_CENTER, pg);

            double prx = px - 22.0 - pw_pg - 22.0;
            hit_add(ui, HIT_STORE_FEAT_PREV, prx, y - 4.0, 22.0, 24.0, 0, 0, CURSOR_POINTER);
            bool hp = is_hovered(ui, HIT_STORE_FEAT_PREV, 0, 0);
            if (hp) cr_fill_rounded(cr, prx, y - 4.0, 22.0, 24.0, 5.0, t->surface_hover);
            cr_draw_glyph(cr, GLYPH_BACK, prx + 11.0, y + 8.0, 10.5, hp ? t->fg_bright : t->muted);
        }
        y += 30.0;

        double fgap = 22.0;
        double fw = floor((cw - fgap * (feat_cols - 1)) / feat_cols);
        double fh = floor(fw * 353.0 / 616.0);
        int fpw = (int)lround(fw * ui->scale);
        int fph = (int)lround(fh * ui->scale);

        size_t base_idx = (size_t)ui->store_feat_page * (size_t)feat_cols;
        for (int c = 0; c < feat_cols; c++) {
            size_t idx = base_idx + (size_t)c;
            if (idx >= feat_vis_cnt) break;
            const StoreItem *it = feat_vis[idx];
            if (shown_feat_cnt < 4) shown_feat_ids[shown_feat_cnt++] = it->appid;

            double fx = mx + pad + (double)c * (fw + fgap);
            double fcell_h = fh + 50.0;
            hit_add(ui, HIT_STORE_OPEN, fx, y, fw, fcell_h, it->appid, 100 + c, CURSOR_POINTER);
            bool hov = is_hovered_xy(ui, fx, y, fw, fcell_h);

            const char *murl = it->main_url[0] ? it->main_url : it->cover_url;
            cairo_surface_t *art = fetch_cover(ui, murl, fpw, fph);
            cr_draw_poster(ui->r, cr, art, fx, y, fw, fh, 6.0, ui->scale, it->name);
            if (hov) cr_stroke_rounded(cr, fx, y, fw, fh, 6.0, 1.25, t->border_hover);

            /* Row 1 below art: Title on left, -XX% + BRL Price on right */
            double r1y = y + fh + 12.0;
            const char *pstr = it->price_str[0] ? it->price_str : (it->is_free ? "Free" : "TBA");
            double pw_p = cr_text_width(ui->r, cr, 12.5, true, pstr);
            double pr_right = fx + fw;
            cr_draw_text(ui->r, cr, pr_right - pw_p - 2.0, r1y, pw_p + 2.0, 12.5, true, t->fg_bright, ALIGN_RIGHT, pstr);
            double pr_used = pw_p + 8.0;
            if (it->discount_pct > 0) {
                char db[16];
                snprintf(db, sizeof(db), "-%d%%", it->discount_pct);
                double dw = cr_text_width(ui->r, cr, 12.0, true, db);
                cr_draw_text(ui->r, cr, pr_right - pr_used - dw - 2.0, r1y + 0.5, dw + 2.0, 12.0, true, t->accent, ALIGN_RIGHT, db);
                pr_used += dw + 12.0;
            }
            cr_draw_text(ui->r, cr, fx, r1y, fw - pr_used - 8.0, 13.0, true,
                         hov ? t->fg_bright : t->fg, ALIGN_LEFT, it->name);

            /* Row 2 below art: Reviews · Tags on left, struck original price on right */
            double r2y = y + fh + 32.0;
            double ow_used = 0.0;
            if (it->discount_pct > 0 && it->orig_price_str[0]) {
                double ow = cr_text_width(ui->r, cr, 10.5, false, it->orig_price_str);
                cr_draw_text(ui->r, cr, pr_right - ow - 1.0, r2y + 0.5, ow + 2.0, 10.5, false, t->dim, ALIGN_RIGHT, it->orig_price_str);
                cr_hline(cr, pr_right - ow, pr_right, r2y + 7.5, t->dim);
                ow_used = ow + 16.0;
            }
            char meta[160] = {0};
            if (it->review_label[0] && it->review_pct > 0 && it->tag_summary[0])
                snprintf(meta, sizeof(meta), "%s %d%% · %s", it->review_label, it->review_pct, it->tag_summary);
            else if (it->review_label[0] && it->review_pct > 0)
                snprintf(meta, sizeof(meta), "%s %d%%", it->review_label, it->review_pct);
            else if (it->tag_summary[0])
                safe_copy(meta, sizeof(meta), it->tag_summary);
            if (meta[0])
                cr_draw_text(ui->r, cr, fx, r2y, fw - ow_used, 11.0, false, t->muted, ALIGN_LEFT, meta);
        }
        y += fh + 50.0 + 26.0;
        cr_hline(cr, mx, mx + mw, y + 0.5, t->border);
    }

    /* ---- Tier 2: Quiet Single-Row Categories Strip ---- */
    double cat_h = 50.0;
    double cat_mid = y + cat_h * 0.5;
    double cx_cat = mx + pad;
    cr_draw_text_mid(ui->r, cr, cx_cat, cat_mid, 86.0, 11.0, false, t->dim, ALIGN_LEFT, "Categories");
    cx_cat += 88.0;

    size_t ncats = store_category_count();
    bool overflowed = false;
    double cat_limit = mx + mw - pad - 76.0;
    for (size_t i = 1; i < ncats; i++) {
        const StoreCategory *cat = store_category_get(i);
        if (!cat) continue;
        double tw = cr_text_width(ui->r, cr, 12.0, false, cat->name) + 20.0;
        if (cx_cat + tw > cat_limit && i + 1 < ncats) { overflowed = true; break; }
        hit_add(ui, HIT_STORE_CAT, cx_cat, y + 11.0, tw, 28.0, cat->tagid, (int)i, CURSOR_POINTER);
        bool chov = is_hovered(ui, HIT_STORE_CAT, cat->tagid, (int)i);
        if (chov) cr_fill_rounded(cr, cx_cat, y + 11.0, tw, 28.0, 6.0, t->surface_hover);
        cr_draw_text_mid(ui->r, cr, cx_cat, cat_mid, tw, 12.0, false,
                         chov ? t->fg_bright : t->muted, ALIGN_CENTER, cat->name);
        cx_cat += tw + 6.0;
    }
    if (overflowed) {
        double mw_btn = 70.0;
        double mx_btn = mx + mw - pad - mw_btn;
        hit_add(ui, HIT_STORE_GENRE_PICKER, mx_btn, y + 11.0, mw_btn, 28.0, 0, 1, CURSOR_POINTER);
        draw_picker_trigger(ui, cr, mx_btn, y + 11.0, mw_btn, 28.0, "More",
                            is_hovered(ui, HIT_STORE_GENRE_PICKER, 0, 1),
                            ui->picker == PICKER_STORE_GENRE, false);
    }
    y += cat_h;
    cr_hline(cr, mx, mx + mw, y + 0.5, t->border);

    /* ---- Tier 3: Smaller 2:3 Portrait Discovery Shelves ---- */
    struct {
        DiscoverShelf shelf;
        const char *title;
        int see_all_id;
    } shelves[4] = {
        { DISCOVER_SPECIALS,    "Specials",     0 },
        { DISCOVER_TOP_SELLERS, "Top Sellers",  1 },
        { DISCOVER_UNDER_50,    "Under R$50",   2 },
        { DISCOVER_NEW,         "New Releases", 3 },
    };

    double gap_x = 18.0;
    int pcols = (int)floor((cw + gap_x) / (168.0 + gap_x));
    if (pcols < 2) pcols = 2;
    if (pcols > 6) pcols = 6;
    double card_w = floor((cw - gap_x * (pcols - 1)) / pcols);
    if (card_w > 204.0) card_w = 204.0;
    double poster_h = floor(card_w * 1.5);
    double cell_h = poster_h + 44.0;

    int drawn_shelves = 0;
    for (int s = 0; s < 4; s++) {
        size_t scnt = 0;
        const StoreItem *sitems = store_get_discover_shelf(ui->sc, shelves[s].shelf, &scnt);
        if (!sitems || scnt == 0) continue;

        const StoreItem *pick[8];
        int pcnt = 0;
        for (size_t i = 0; i < scnt && pcnt < pcols; i++) {
            if (!sitems[i].cover_url[0]) continue;
            if (ui->store_hide_owned && steam_find_game(ui->st, sitems[i].appid) != NULL) continue;
            if (s == 0 && appid_in_set(sitems[i].appid, shown_feat_ids, shown_feat_cnt)) continue;
            pick[pcnt++] = &sitems[i];
        }
        if (pcnt == 0) continue;

        if (drawn_shelves > 0) {
            cr_hline(cr, mx + pad, mx + mw - pad, y + 0.5, (Color){0.11, 0.11, 0.13, 1.0});
        }
        y += 26.0;

        /* Shelf header + quiet 'See all →' */
        cr_draw_text_mid(ui->r, cr, mx + pad, y + 8.0, 220.0, 13.0, true, t->fg, ALIGN_LEFT, shelves[s].title);
        double sw_all = 76.0;
        hit_add(ui, HIT_STORE_SHELF_ALL, mx + mw - pad - sw_all, y - 4.0, sw_all, 24.0,
                (uint32_t)shelves[s].see_all_id, s, CURSOR_POINTER);
        bool hsa = is_hovered(ui, HIT_STORE_SHELF_ALL, (uint32_t)shelves[s].see_all_id, s);
        cr_draw_text_mid(ui->r, cr, mx + mw - pad - sw_all, y + 8.0, sw_all, 11.5, false,
                         hsa ? t->fg_bright : t->muted, ALIGN_RIGHT, "See all →");
        y += 30.0;

        if (y + cell_h > body_y - 20.0 && y < body_y + body_h + 20.0) {
            for (int c = 0; c < pcnt; c++) {
                double cx = mx + pad + (double)c * (card_w + gap_x);
                draw_store_poster_card(ui, cr, pick[c], cx, y, card_w, poster_h, 200 + s * 16 + c, false);
            }
        }
        y += cell_h + 28.0;
        drawn_shelves++;
    }

    double total_h = (y - start_y) + 28.0;
    ui->main_max_scroll = total_h > body_h ? (total_h - body_h) : 0.0;
    if (ui->main_scroll > ui->main_max_scroll) ui->main_scroll = ui->main_max_scroll;
    if (ui->main_scroll < 0.0) ui->main_scroll = 0.0;

    cairo_restore(cr);
}

static void draw_store_view(UiApp *ui, cairo_t *cr, double mx, double my, double mw, double mh) {
    Theme *t = &ui->r->theme;
    double pad = 32.0;
    double hdr_h = 46.0;
    double mid_y = my + hdr_h * 0.5;

    /* Fixed Top Store Bar: flat monochrome tabs (zero redundant 'Store' word, Specimen 01) */
    struct { StoreTab tab; const char *lbl; } tabs[6] = {
        { STORE_TAB_DISCOVER,    "Discover" },
        { STORE_TAB_SPECIALS,    "Specials" },
        { STORE_TAB_TOP_SELLERS, "Top Sellers" },
        { STORE_TAB_NEW,         "New" },
        { STORE_TAB_UPCOMING,    "Upcoming" },
        { STORE_TAB_FREE,        "Free" },
    };
    double tx = mx + pad;
    double sw = 246.0;
    double sx = mx + mw - pad - sw;
    for (int i = 0; i < 6; i++) {
        bool act = (ui->store_q.tab == tabs[i].tab);
        double tw = cr_text_width(ui->r, cr, 12.0, act, tabs[i].lbl) + 22.0;
        if (tx + tw > sx - 14.0) break;
        hit_add(ui, HIT_STORE_TAB, tx, my + 9.0, tw, 28.0, (uint32_t)tabs[i].tab, i, CURSOR_POINTER);
        bool hov = is_hovered(ui, HIT_STORE_TAB, (uint32_t)tabs[i].tab, i);
        if (act || hov) cr_fill_rounded(cr, tx, my + 9.0, tw, 28.0, 6.0, t->surface_hover);
        cr_draw_text_mid(ui->r, cr, tx, mid_y, tw, 12.0, act,
                         act ? t->fg_bright : (hov ? t->fg : t->muted), ALIGN_CENTER, tabs[i].lbl);
        tx += tw + 4.0;
    }

    /* Right-aligned Store search box */
    hit_add(ui, HIT_STORE_SEARCH_BOX, sx, my + 9.0, sw, 28.0, 0, 0, CURSOR_TEXT);
    te_draw(&ui->te_store_search, ui->r, cr, sx, my + 9.0, sw, 28.0, 11.5,
            ui->focus == FOCUS_STORE_SEARCH, "Search store...");
    if (ui->te_store_search.len > 0) {
        hit_add(ui, HIT_STORE_SEARCH_CLEAR, sx + sw - 22.0, my + 11.0, 20.0, 24.0, 0, 0, CURSOR_POINTER);
        bool hcl = is_hovered(ui, HIT_STORE_SEARCH_CLEAR, 0, 0);
        cr_draw_glyph(cr, GLYPH_CLOSE, sx + sw - 12.0, my + 23.0, 9.5, hcl ? t->fg_bright : t->muted);
    }

    cr_hline(cr, mx, mx + mw, my + hdr_h - 0.5, t->border);

    double body_y = my + hdr_h;
    double body_h = mh - hdr_h;

    if (ui->store_q.tab == STORE_TAB_DISCOVER) {
        draw_store_discover_body(ui, cr, mx, body_y, mw, body_h);
        return;
    }

    /* ---- Mode B: Browse / Tab / Category / Search with quiet inline Filter Bar ---- */
    bool is_search = (ui->store_q.tab == STORE_TAB_SEARCH);
    bool hide_owned = is_search ? ui->store_search_hide_owned : ui->store_hide_owned;

    double flt_h = 42.0;
    double fmid = body_y + flt_h * 0.5;

    size_t raw_cnt = 0;
    const StoreItem *raw_items = is_search
                                     ? store_get_search_items(ui->sc, &raw_cnt)
                                     : store_get_browse_items(ui->sc, &raw_cnt);
    bool loading = is_search ? store_is_search_loading(ui->sc) : store_is_browse_loading(ui->sc);

    /* Left: clean live count (zero redundant label repetition!) */
    char cnt_lbl[96] = {0};
    if (loading) {
        safe_copy(cnt_lbl, sizeof(cnt_lbl), "Loading...");
    } else if (is_search) {
        snprintf(cnt_lbl, sizeof(cnt_lbl), "%zu %s", raw_cnt, raw_cnt == 1 ? "result" : "results");
    } else {
        uint32_t tot = store_get_browse_total(ui->sc);
        if (ui->store_q.price == STORE_PRICE_UNDER_50) tot = (uint32_t)raw_cnt;
        char cnum[32];
        format_commas(tot > 0 ? tot : (uint32_t)raw_cnt, cnum, sizeof(cnum));
        snprintf(cnt_lbl, sizeof(cnt_lbl), "%s games", cnum);
    }
    cr_draw_text_mid(ui->r, cr, mx + pad, fmid, 240.0, 12.0, false, t->muted, ALIGN_LEFT, cnt_lbl);

    /* Right: quiet resting pickers (Specimen 03) + Hide owned toggle */
    double rx = mx + mw - pad;

    /* Hide owned compact switch */
    rx -= 30.0;
    hit_add(ui, HIT_STORE_HIDE_OWNED, rx - 82.0, body_y + 7.0, 114.0, 28.0, 0, 0, CURSOR_POINTER);
    bool hho = is_hovered(ui, HIT_STORE_HIDE_OWNED, 0, 0);
    cr_draw_switch(ui->r, cr, rx, body_y + 13.5, hide_owned, hho);
    rx -= 82.0;
    cr_draw_text_mid(ui->r, cr, rx, fmid, 76.0, 11.5, false,
                     hho ? t->fg_bright : t->muted, ALIGN_RIGHT, "Hide owned");
    rx -= 16.0;

    if (!is_search) {
        /* Price picker (hidden on Free tab) */
        if (ui->store_q.tab != STORE_TAB_FREE) {
            const char *plbl = store_price_label(ui->store_q.price);
            double pw_p = cr_text_width(ui->r, cr, 11.5, false, plbl) + 32.0;
            rx -= pw_p;
            hit_add(ui, HIT_STORE_PRICE_PICKER, rx, body_y + 7.0, pw_p, 28.0, 0, 0, CURSOR_POINTER);
            draw_picker_trigger(ui, cr, rx, body_y + 7.0, pw_p, 28.0, plbl,
                                is_hovered(ui, HIT_STORE_PRICE_PICKER, 0, 0),
                                ui->picker == PICKER_STORE_PRICE, false);
            rx -= 10.0;
        }

        /* Sort picker */
        const char *slbl = store_sort_label(ui->store_q.sort);
        double sw_p = cr_text_width(ui->r, cr, 11.5, false, slbl) + 32.0;
        rx -= sw_p;
        hit_add(ui, HIT_STORE_SORT_PICKER, rx, body_y + 7.0, sw_p, 28.0, 0, 0, CURSOR_POINTER);
        draw_picker_trigger(ui, cr, rx, body_y + 7.0, sw_p, 28.0, slbl,
                            is_hovered(ui, HIT_STORE_SORT_PICKER, 0, 0),
                            ui->picker == PICKER_STORE_SORT, false);
        rx -= 10.0;

        /* Genre picker */
        const char *glbl = store_category_name(ui->store_q.tagid);
        double gw_p = cr_text_width(ui->r, cr, 11.5, false, glbl) + 32.0;
        if (gw_p > 168.0) gw_p = 168.0;
        rx -= gw_p;
        hit_add(ui, HIT_STORE_GENRE_PICKER, rx, body_y + 7.0, gw_p, 28.0, 0, 0, CURSOR_POINTER);
        draw_picker_trigger(ui, cr, rx, body_y + 7.0, gw_p, 28.0, glbl,
                            is_hovered(ui, HIT_STORE_GENRE_PICKER, 0, 0),
                            ui->picker == PICKER_STORE_GENRE, false);
    }

    cr_hline(cr, mx, mx + mw, body_y + flt_h - 0.5, t->border);

    double grid_y = body_y + flt_h;
    double grid_h = body_h - flt_h;

    if (loading) {
        ui->main_max_scroll = 0.0;
        cr_draw_text(ui->r, cr, mx + pad, grid_y + 48.0, mw - pad * 2.0, 12.5, false, t->muted, ALIGN_CENTER,
                     "Loading Steam Store...");
        return;
    }

    /* Filter owned if Hide owned is active */
    size_t *order = NULL;
    size_t ocnt = 0;
    if (raw_items && raw_cnt > 0) {
        order = malloc(raw_cnt * sizeof(size_t));
        if (order) {
            for (size_t i = 0; i < raw_cnt; i++) {
                if (hide_owned && steam_find_game(ui->st, raw_items[i].appid) != NULL) continue;
                order[ocnt++] = i;
            }
        }
    }

    if (!order || ocnt == 0) {
        free(order);
        ui->main_max_scroll = 0.0;
        cr_draw_text(ui->r, cr, mx + pad, grid_y + 48.0, mw - pad * 2.0, 12.5, false, t->muted, ALIGN_CENTER,
                     is_search ? "No Store results found" : "No games match these filters");
        return;
    }

    bool lmore = (!is_search && store_is_browse_loading_more(ui->sc));
    cairo_save(cr);
    cairo_rectangle(cr, mx, grid_y, mw, grid_h);
    cairo_clip(cr);
    draw_store_card_grid(ui, cr, mx, grid_y, mw, grid_h, raw_items, order, ocnt, false, lmore);
    cairo_restore(cr);
    free(order);

    /* Infinite scroll pagination trigger near bottom */
    if (!is_search && !ui->sync_covers && store_browse_has_more(ui->sc) &&
        !store_is_browse_loading_more(ui->sc) &&
        (ui->main_max_scroll <= 0.0 || ui->main_scroll >= ui->main_max_scroll - 380.0)) {
        store_req_browse_more(ui->sc);
    }
}

static const StoreItem *g_wl_items = NULL;
static WishlistSort g_wl_sort = WL_SORT_ON_SALE;

static int cmp_wl_idx(const void *a, const void *b) {
    const StoreItem *sa = &g_wl_items[*(const size_t *)a];
    const StoreItem *sb = &g_wl_items[*(const size_t *)b];
    switch (g_wl_sort) {
    case WL_SORT_ON_SALE:
        if ((sa->discount_pct > 0) != (sb->discount_pct > 0)) return sa->discount_pct > 0 ? -1 : 1;
        if (sa->discount_pct != sb->discount_pct) return sa->discount_pct > sb->discount_pct ? -1 : 1;
        return strcasecmp(sa->name, sb->name);
    case WL_SORT_DISCOUNT:
        if (sa->discount_pct != sb->discount_pct) return sa->discount_pct > sb->discount_pct ? -1 : 1;
        return strcasecmp(sa->name, sb->name);
    case WL_SORT_PRICE: {
        int pa = sa->final_cents > 0 ? sa->final_cents : 99999999;
        int pb = sb->final_cents > 0 ? sb->final_cents : 99999999;
        if (pa != pb) return pa < pb ? -1 : 1;
        return strcasecmp(sa->name, sb->name);
    }
    case WL_SORT_ADDED:
        if (sa->date_added != sb->date_added) return sa->date_added > sb->date_added ? -1 : 1;
        return strcasecmp(sa->name, sb->name);
    case WL_SORT_NAME:
        return strcasecmp(sa->name, sb->name);
    }
    return 0;
}

static void draw_wishlist_view(UiApp *ui, cairo_t *cr, double mx, double my, double mw, double mh) {
    Theme *t = &ui->r->theme;
    double hdr_h = 48.0;
    double mid_y = my + hdr_h * 0.5;
    double ctl_y = my + 10.0;

    size_t cnt = 0;
    const StoreItem *items = store_get_wishlist(ui->sc, &cnt);
    int on_sale = store_wishlist_sale_count(ui->sc);

    cr_draw_text_mid(ui->r, cr, mx + 24.0, mid_y, 120.0, 16.0, true, t->fg_bright, ALIGN_LEFT, "Wishlist");
    double tw = cr_text_width(ui->r, cr, 16.0, true, "Wishlist");

    char meta[64];
    snprintf(meta, sizeof(meta), "%zu %s", cnt, cnt == 1 ? "game" : "games");
    double mx_meta = mx + 24.0 + tw + 12.0;
    cr_draw_text_mid(ui->r, cr, mx_meta, mid_y + 1.0, 120.0, 11.0, false, t->muted, ALIGN_LEFT, meta);
    if (on_sale > 0) {
        double mw_base = cr_text_width(ui->r, cr, 11.0, false, meta);
        char sale_s[48];
        snprintf(sale_s, sizeof(sale_s), " · %d on sale", on_sale);
        cr_draw_text_mid(ui->r, cr, mx_meta + mw_base, mid_y + 1.0, 140.0, 11.0, true, t->accent, ALIGN_LEFT, sale_s);
    }

    /* Right controls: Flat Grid/List icons, quiet Wishlist Sort picker, Sign in (QR) when unauthenticated */
    double rx = mx + mw - 24.0;
    rx -= 58.0;
    hit_add(ui, HIT_VIEW_GRID, rx, ctl_y, 28, 28, 0, 0, CURSOR_POINTER);
    hit_add(ui, HIT_VIEW_LIST, rx + 30, ctl_y, 28, 28, 0, 0, CURSOR_POINTER);
    if (!ui->st->config.list_view || is_hovered(ui, HIT_VIEW_GRID, 0, 0))
        cr_fill_rounded(cr, rx, ctl_y, 28, 28, t->inner_radius, t->surface_hover);
    if (ui->st->config.list_view || is_hovered(ui, HIT_VIEW_LIST, 0, 0))
        cr_fill_rounded(cr, rx + 30, ctl_y, 28, 28, t->inner_radius, t->surface_hover);
    cr_draw_glyph(cr, GLYPH_GRID, rx + 14, ctl_y + 14, 12.5, !ui->st->config.list_view ? t->fg_bright : t->muted);
    cr_draw_glyph(cr, GLYPH_LIST, rx + 44, ctl_y + 14, 12.5, ui->st->config.list_view ? t->fg_bright : t->muted);

    rx -= (126.0 + 10.0);
    hit_add(ui, HIT_WL_SORT_TRIGGER, rx, ctl_y, 126, 28, 0, 0, CURSOR_POINTER);
    draw_picker_trigger(ui, cr, rx, ctl_y, 126, 28, wl_sort_label(ui->wl_sort),
                        is_hovered(ui, HIT_WL_SORT_TRIGGER, 0, 0), ui->picker == PICKER_WL_SORT, false);

    if (!store_is_signed_in(ui->sc)) {
        double aw = 122.0;
        rx -= (aw + 10.0);
        hit_add(ui, HIT_WL_AUTH_BTN, rx, ctl_y, aw, 28, 0, 0, CURSOR_POINTER);
        draw_button(ui, cr, rx, ctl_y, aw, 28, "Sign in (QR)",
                    GLYPH_USER, true, true, false,
                    is_hovered(ui, HIT_WL_AUTH_BTN, 0, 0), false);
    }

    cr_hline(cr, mx, mx + mw, my + hdr_h - 0.5, t->border);

    double body_y = my + hdr_h;
    double body_h = mh - hdr_h;

    if (store_is_wishlist_loading(ui->sc)) {
        ui->main_max_scroll = 0.0;
        cr_draw_text(ui->r, cr, mx + 24, body_y + 44, mw - 48, 12.5, false, t->muted, ALIGN_CENTER,
                     "Loading your Steam Wishlist...");
        return;
    }
    if (!items || cnt == 0) {
        ui->main_max_scroll = 0.0;
        cr_draw_text(ui->r, cr, mx + 24, body_y + 44, mw - 48, 12.5, false, t->muted, ALIGN_CENTER,
                     "Your Steam Wishlist is empty (or set to private)");
        return;
    }

    /* Filter + Sort indices */
    size_t *order = malloc(cnt * sizeof(size_t));
    if (!order) return;
    size_t ocnt = 0;
    const char *q = ui->te_filter.buf;
    for (size_t i = 0; i < cnt; i++) {
        if (q[0] && !strcasestr(items[i].name, q) && !strcasestr(items[i].developer, q)) continue;
        order[ocnt++] = i;
    }
    if (ocnt > 1) {
        g_wl_items = items;
        g_wl_sort = ui->wl_sort;
        qsort(order, ocnt, sizeof(size_t), cmp_wl_idx);
    }

    cairo_save(cr);
    cairo_rectangle(cr, mx, body_y, mw, body_h);
    cairo_clip(cr);

    if (!ui->st->config.list_view) {
        draw_store_card_grid(ui, cr, mx, body_y, mw, body_h, items, order, ocnt, true, false);
    } else {
        double col_hdr_h = 30.0, row_h = 52.0, pad = 20.0;
        double total_h = col_hdr_h + (double)ocnt * row_h + 16.0;
        ui->main_max_scroll = total_h > body_h ? (total_h - body_h) : 0.0;
        if (ui->main_scroll > ui->main_max_scroll) ui->main_scroll = ui->main_max_scroll;
        if (ui->main_scroll < 0.0) ui->main_scroll = 0.0;

        cr_hline(cr, mx + pad, mx + mw - pad, body_y + col_hdr_h - 0.5, t->border);
        double c_act = mx + mw - pad - 102.0;
        double c_pr  = c_act - 100.0;
        double c_dc  = c_pr - 62.0;
        double c_rev = c_dc - 234.0;
        double c_tit = mx + pad + 38.0;
        double hmid = body_y + col_hdr_h * 0.5;

        cr_draw_text_mid(ui->r, cr, c_tit, hmid, c_rev - c_tit - 12, 10.5, false, t->muted, ALIGN_LEFT, "Title");
        cr_draw_text_mid(ui->r, cr, c_rev, hmid, 224, 10.5, false, t->muted, ALIGN_LEFT, "Reviews");
        cr_draw_text_mid(ui->r, cr, c_dc, hmid, 54, 10.5, false, t->muted, ALIGN_RIGHT, "Sale");
        cr_draw_text_mid(ui->r, cr, c_pr, hmid, 90, 10.5, false, t->muted, ALIGN_RIGHT, "Price");

        cairo_save(cr);
        cairo_rectangle(cr, mx, body_y + col_hdr_h, mw, body_h - col_hdr_h);
        cairo_clip(cr);

        int tw = (int)lround(26.0 * ui->scale);
        int th = (int)lround(39.0 * ui->scale);
        for (size_t i = 0; i < ocnt; i++) {
            double ry = body_y + col_hdr_h + (double)i * row_h - ui->main_scroll;
            if (ry + row_h < body_y + col_hdr_h - 10.0 || ry > body_y + body_h + 10.0) continue;

            const StoreItem *it = &items[order[i]];
            hit_add(ui, HIT_STORE_OPEN, mx + pad - 6, ry + 2, mw - pad * 2 + 12, row_h - 4,
                    it->appid, (int)i, CURSOR_POINTER);
            bool rhov = is_hovered_xy(ui, mx + pad - 6, ry + 2, mw - pad * 2 + 12, row_h - 4);
            if (rhov) cr_fill_rounded(cr, mx + pad - 6, ry + 2, mw - pad * 2 + 12, row_h - 4, 6, t->surface_hover);

            cairo_surface_t *cov = fetch_cover(ui, it->cover_url, tw, th);
            cr_draw_poster(ui->r, cr, cov, mx + pad, ry + 6.5, 26.0, 39.0, 3.0, ui->scale, it->name);

            double rmid = ry + row_h * 0.5;
            cr_draw_text(ui->r, cr, c_tit, ry + 10.0, c_rev - c_tit - 16, 12.5, false,
                         rhov ? t->fg_bright : t->fg, ALIGN_LEFT, it->name);
            cr_draw_text(ui->r, cr, c_tit, ry + 28.0, c_rev - c_tit - 16, 10.5, false, t->muted, ALIGN_LEFT,
                         it->developer[0] ? it->developer : (it->release_str[0] ? it->release_str : "Steam"));

            char rstr[80] = "—";
            if (it->review_label[0] && it->review_pct > 0)
                snprintf(rstr, sizeof(rstr), "%s (%d%%)", it->review_label, it->review_pct);
            cr_draw_text_mid(ui->r, cr, c_rev, rmid, 224, 10.5, false, t->muted, ALIGN_LEFT, rstr);

            if (it->discount_pct > 0) {
                char dstr[16];
                snprintf(dstr, sizeof(dstr), "-%d%%", it->discount_pct);
                cr_draw_text_mid(ui->r, cr, c_dc, rmid, 54, 11.5, true, t->accent, ALIGN_RIGHT, dstr);
            }
            const char *pstr = it->price_str[0] ? it->price_str : (it->is_free ? "Free" : "TBA");
            cr_draw_text_mid(ui->r, cr, c_pr, rmid, 90, 11.5, it->discount_pct > 0,
                             it->discount_pct > 0 ? t->fg_bright : t->fg, ALIGN_RIGHT, pstr);

            /* Buy in Helium + Remove Wishlist */
            hit_add(ui, HIT_STORE_BUY_HELIUM, c_act + 8, ry + 12, 56, 28, it->appid, (int)i, CURSOR_POINTER);
            draw_button(ui, cr, c_act + 8, ry + 12, 56, 28, "Buy", GLYPH_EXTERNAL, false, false, false,
                        is_hovered(ui, HIT_STORE_BUY_HELIUM, it->appid, (int)i), false);

            hit_add(ui, HIT_STORE_TOGGLE_WL, c_act + 70, ry + 12, 28, 28, it->appid, (int)i, CURSOR_POINTER);
            bool rh = is_hovered(ui, HIT_STORE_TOGGLE_WL, it->appid, (int)i);
            if (rh) cr_fill_rounded(cr, c_act + 70, ry + 12, 28, 28, 5, t->surface);
            cr_draw_glyph(cr, GLYPH_CLOSE, c_act + 84, ry + 26, 10.0, rh ? t->danger : t->muted);
        }
        cairo_restore(cr);
    }

    cairo_restore(cr);
    free(order);
}

static void draw_store_detail_view(UiApp *ui, cairo_t *cr, double mx, double my, double mw, double mh) {
    Theme *t = &ui->r->theme;
    const StoreDetail *sd = store_get_detail(ui->sc);

    if (store_is_detail_loading(ui->sc) || !sd || !sd->loaded) {
        ui->main_max_scroll = 0.0;
        cr_draw_text(ui->r, cr, mx + 24, my + 48, mw - 48, 12.5, false, t->muted, ALIGN_CENTER,
                     "Loading Store page & ProtonDB report...");
        return;
    }

    const StoreItem *it = &sd->base;
    bool owned = (steam_find_game(ui->st, it->appid) != NULL);
    bool wled = store_is_wishlisted(ui->sc, it->appid);

    cairo_save(cr);
    cairo_rectangle(cr, mx, my, mw, mh);
    cairo_clip(cr);

    double pad = 32.0;
    double cw = mw - pad * 2.0;
    double y = my + 28.0 - ui->main_scroll;
    double start_y = y;

    /* Header: exact 136x204 2:3 poster parity with Library Detail */
    double post_w = 136.0, post_h = 204.0;
    int pw = (int)lround(post_w * ui->scale);
    int ph = (int)lround(post_h * ui->scale);
    cairo_surface_t *cov = fetch_cover(ui, it->cover_url, pw, ph);
    cr_draw_poster(ui->r, cr, cov, mx + pad, y, post_w, post_h, 6.0, ui->scale, it->name);

    double ix = mx + pad + post_w + 26.0;
    double iw = mx + mw - pad - ix;
    if (iw < 240.0) iw = 240.0;

    cr_draw_text(ui->r, cr, ix, y + 4.0, iw, 22.0, true, t->fg_bright, ALIGN_LEFT, it->name);

    char sub[384];
    snprintf(sub, sizeof(sub), "%s%s%s%s%s",
             it->developer[0] ? it->developer : "Steam",
             (it->publisher[0] && strcasecmp(it->publisher, it->developer) != 0) ? " · " : "",
             (it->publisher[0] && strcasecmp(it->publisher, it->developer) != 0) ? it->publisher : "",
             it->release_str[0] ? " · " : "",
             it->release_str[0] ? it->release_str : "");
    cr_draw_text(ui->r, cr, ix, y + 36.0, iw, 12.0, false, t->muted, ALIGN_LEFT, sub);

    /* Inline signal strip: Steam Reviews · ProtonDB Tier · Platforms */
    char sig[256] = {0};
    size_t sp = 0;
    if (it->review_label[0] && it->review_pct > 0) {
        char rcnt[24];
        if (it->review_count >= 1000000)
            snprintf(rcnt, sizeof(rcnt), "%.1fM", (double)it->review_count / 1e6);
        else if (it->review_count >= 1000)
            snprintf(rcnt, sizeof(rcnt), "%d,%03d", it->review_count / 1000, it->review_count % 1000);
        else
            snprintf(rcnt, sizeof(rcnt), "%d", it->review_count);
        sp += (size_t)snprintf(sig + sp, sizeof(sig) - sp, "%s (%d%% of %s)",
                               it->review_label, it->review_pct, rcnt);
    }
    if (sd->protondb_tier[0]) {
        char tier_cap[24];
        safe_copy(tier_cap, sizeof(tier_cap), sd->protondb_tier);
        if (tier_cap[0]) tier_cap[0] = (char)toupper((unsigned char)tier_cap[0]);
        sp += (size_t)snprintf(sig + sp, sizeof(sig) - sp, "%sProtonDB: %s",
                               sp ? "  ·  " : "", tier_cap);
    }
    if (it->lin_ok || it->win_ok) {
        snprintf(sig + sp, sizeof(sig) - sp, "%s%s",
                 sp ? "  ·  " : "",
                 (it->lin_ok && it->win_ok) ? "Linux · Windows" : (it->lin_ok ? "Linux" : "Windows (Proton)"));
    }
    if (sig[0]) cr_draw_text(ui->r, cr, ix, y + 64.0, iw, 11.5, false, t->fg, ALIGN_LEFT, sig);

    /* Price / Owned row */
    double py_price = y + 98.0;
    double px_cur = ix;
    if (owned) {
        cr_draw_text_mid(ui->r, cr, px_cur, py_price + 9.0, 200.0, 12.5, false, t->muted, ALIGN_LEFT, "In Library");
    } else {
        if (it->discount_pct > 0) {
            char db[16];
            snprintf(db, sizeof(db), "-%d%%", it->discount_pct);
            double dw = cr_text_width(ui->r, cr, 13.0, true, db);
            cr_draw_text_mid(ui->r, cr, px_cur, py_price + 9.0, dw + 4.0, 13.0, true, t->accent, ALIGN_LEFT, db);
            px_cur += dw + 10.0;
        }
        const char *pstr = it->price_str[0] ? it->price_str : (it->is_free ? "Free" : "TBA");
        cr_draw_text_mid(ui->r, cr, px_cur, py_price + 9.0, 140.0, 15.0, true, t->fg_bright, ALIGN_LEFT, pstr);
        px_cur += cr_text_width(ui->r, cr, 15.0, true, pstr) + 10.0;
        if (it->discount_pct > 0 && it->orig_price_str[0]) {
            double ow = cr_text_width(ui->r, cr, 11.5, false, it->orig_price_str);
            cr_draw_text_mid(ui->r, cr, px_cur, py_price + 10.0, ow + 4, 11.5, false, t->muted, ALIGN_LEFT, it->orig_price_str);
            cr_hline(cr, px_cur, px_cur + ow, py_price + 10.5, t->muted);
        }
    }

    /* Action buttons (1 primary + quiet secondary matching Library Detail) */
    double by = y + post_h - 36.0;
    double bx = ix;
    if (owned) {
        hit_add(ui, HIT_STORE_OPEN_LIB, bx, by, 152, 36, it->appid, 0, CURSOR_POINTER);
        draw_button(ui, cr, bx, by, 152, 36, "Open in Library", GLYPH_GAMEPAD, true, true, false,
                    is_hovered(ui, HIT_STORE_OPEN_LIB, it->appid, 0), false);
        bx += 164.0;
    } else {
        hit_add(ui, HIT_STORE_BUY_HELIUM, bx, by, 154, 36, it->appid, 0, CURSOR_POINTER);
        draw_button(ui, cr, bx, by, 154, 36, it->is_free ? "Get in Helium" : "Buy in Helium",
                    GLYPH_EXTERNAL, true, true, false,
                    is_hovered(ui, HIT_STORE_BUY_HELIUM, it->appid, 0), false);
        bx += 166.0;

        double ww = wled ? 116.0 : 102.0;
        hit_add(ui, HIT_STORE_TOGGLE_WL, bx, by, ww, 36, it->appid, 0, CURSOR_POINTER);
        draw_quiet_button(ui, cr, bx, by, ww, 36, wled ? "Wishlisted" : "Wishlist",
                          wled ? GLYPH_HEART_FILLED : GLYPH_HEART, true, false,
                          is_hovered(ui, HIT_STORE_TOGGLE_WL, it->appid, 0), wled);
        bx += ww + 8.0;
    }

    hit_add(ui, HIT_STORE_OPEN_STEAM, bx, by, 128, 36, it->appid, 0, CURSOR_POINTER);
    draw_quiet_button(ui, cr, bx, by, 128, 36, "Open in Steam", GLYPH_STORE, true, false,
                      is_hovered(ui, HIT_STORE_OPEN_STEAM, it->appid, 0), false);

    y += post_h + 26.0;
    cr_hline(cr, mx, mx + mw, y + 0.5, t->border);
    y += 22.0;

    /* About section + clickable genre/tag links */
    cr_draw_text(ui->r, cr, mx + pad, y, cw, 11.5, true, t->fg, ALIGN_LEFT, "About");
    y += 24.0;
    if (sd->short_desc[0]) {
        double dh = cr_draw_text_wrap(ui->r, cr, mx + pad, y, cw, 12.5, t->fg, ALIGN_LEFT, sd->short_desc, 6);
        y += dh + 14.0;
    }
            if (sd->genre_count > 0) {
                double gx = mx + pad;
                for (int gi = 0; gi < sd->genre_count; gi++) {
                    const char *gn = sd->genre_names[gi];
                    uint32_t tid = sd->genre_tagids[gi];
                    double tw_g = cr_text_width(ui->r, cr, 11.5, false, gn);
                    if (gx + tw_g > mx + mw - pad) break;
                    if (tid > 0) {
                        hit_add(ui, HIT_STORE_DETAIL_GENRE, gx - 6.0, y - 3.0, tw_g + 12.0, 24.0, tid, gi, CURSOR_POINTER);
                        bool gh = is_hovered(ui, HIT_STORE_DETAIL_GENRE, tid, gi);
                        if (gh) cr_fill_rounded(cr, gx - 6.0, y - 3.0, tw_g + 12.0, 24.0, 5.0, t->surface_hover);
                        cr_draw_text_mid(ui->r, cr, gx, y + 9.0, tw_g + 4.0, 11.5, false,
                                         gh ? t->fg_bright : t->muted, ALIGN_LEFT, gn);
                    } else {
                        cr_draw_text_mid(ui->r, cr, gx, y + 9.0, tw_g + 4.0, 11.5, false, t->muted, ALIGN_LEFT, gn);
                    }
                    gx += tw_g;
                    if (gi + 1 < sd->genre_count) {
                        cr_draw_text_mid(ui->r, cr, gx, y + 9.0, 20.0, 11.5, false, t->dim, ALIGN_CENTER, "·");
                        gx += 20.0;
                    }
                }
                y += 28.0;
            } else if (sd->genres[0]) {
        cr_draw_text(ui->r, cr, mx + pad, y, cw, 11.5, false, t->muted, ALIGN_LEFT, sd->genres);
        y += 26.0;
    }

    /* Screenshots section */
    if (sd->shot_count > 0) {
        y += 10.0;
        cr_hline(cr, mx + pad, mx + mw - pad, y + 0.5, t->border);
        y += 22.0;
        cr_draw_text(ui->r, cr, mx + pad, y, cw, 11.5, true, t->fg, ALIGN_LEFT, "Screenshots");
        y += 26.0;

        int cols = 3;
        double gap = 16.0;
        double shot_w = floor((cw - gap * (cols - 1)) / cols);
        double shot_h = floor(shot_w * 9.0 / 16.0);
        int spw = (int)lround(shot_w * ui->scale);
        int sph = (int)lround(shot_h * ui->scale);

        for (int i = 0; i < sd->shot_count; i++) {
            int row = i / cols;
            int col = i % cols;
            double sx = mx + pad + (double)col * (shot_w + gap);
            double sy = y + (double)row * (shot_h + gap);
            hit_add(ui, HIT_STORE_SHOT, sx, sy, shot_w, shot_h, (uint32_t)i, i, CURSOR_POINTER);
            bool sh = is_hovered(ui, HIT_STORE_SHOT, (uint32_t)i, i);
            const char *surl = sd->screenshots_thumb[i][0] ? sd->screenshots_thumb[i] : sd->screenshots[i];
            cairo_surface_t *ss = fetch_cover(ui, surl, spw, sph);
            cr_draw_poster(ui->r, cr, ss, sx, sy, shot_w, shot_h, 6.0, ui->scale, "");
            if (sh) cr_stroke_rounded(cr, sx, sy, shot_w, shot_h, 6.0, 1.25, t->border_hover);
        }
        int srows = (sd->shot_count + cols - 1) / cols;
        y += (double)srows * (shot_h + gap);
    }

    /* More Like This (compact 6-up unowned similar games) */
    if (sd->similar_count > 0) {
        double gap_x = 18.0;
        int pcols = (int)floor((cw + gap_x) / (168.0 + gap_x));
        if (pcols < 2) pcols = 2;
        if (pcols > 6) pcols = 6;
        const StoreItem *sim_pick[6];
        int sim_n = 0;
        for (int i = 0; i < sd->similar_count && sim_n < pcols; i++) {
            if (ui->store_hide_owned && steam_find_game(ui->st, sd->similar[i].appid) != NULL) continue;
            sim_pick[sim_n++] = &sd->similar[i];
        }
        if (sim_n > 0) {
            y += 10.0;
            cr_hline(cr, mx + pad, mx + mw - pad, y + 0.5, t->border);
            y += 22.0;
            cr_draw_text(ui->r, cr, mx + pad, y, cw, 11.5, true, t->fg, ALIGN_LEFT, "More Like This");
            y += 26.0;

            double card_w = floor((cw - gap_x * (pcols - 1)) / pcols);
            if (card_w > 204.0) card_w = 204.0;
            double poster_h = floor(card_w * 1.5);
            for (int c = 0; c < sim_n; c++) {
                double cx = mx + pad + (double)c * (card_w + gap_x);
                draw_store_poster_card(ui, cr, sim_pick[c], cx, y, card_w, poster_h, 500 + c, false);
            }
            y += poster_h + 48.0;
        }
    }

    double total_h = (y - start_y) + 32.0;
    ui->main_max_scroll = total_h > mh ? (total_h - mh) : 0.0;
    if (ui->main_scroll > ui->main_max_scroll) ui->main_scroll = ui->main_max_scroll;
    if (ui->main_scroll < 0.0) ui->main_scroll = 0.0;

    cairo_restore(cr);
}

/* ---------- Settings Popover ---------- */

static void draw_settings_popover(UiApp *ui, cairo_t *cr) {
    if (!ui->settings_open) return;
    Theme *t = &ui->r->theme;

    /* Pure #09090b opaque popover with 1px #27272a hairline (matching wlfm & popover_display.png) */
    int n_acts = ui->st->steam_running ? 4 : 3;
    double pw = 296.0;
    double ph = 12.0 + 5.0 * 32.0 + 13.0 + (double)n_acts * 28.0 + 8.0;
    double px = ui->lw - pw - 12.0;
    double py = TOPBAR_H + 6.0;

    hit_add(ui, HIT_SET_POPOVER_BODY, px, py, pw, ph, 0, 0, CURSOR_DEFAULT);
    cr_fill_rounded(cr, px, py, pw, ph, t->popover_radius, t->bg);
    cr_stroke_rounded(cr, px, py, pw, ph, t->popover_radius, 1.0, t->border);

    double x = px + 14.0;
    double sw_x = px + pw - 14.0 - 28.0;
    double y = py + 10.0;

    struct { const char *lbl; HitKind hk; bool on; } toggles[4] = {
        { "Auto-close Steam", HIT_SET_AUTO_CLOSE, ui->st->config.auto_close_steam },
        { "GameMode",         HIT_SET_DEF_GM,     ui->st->config.default_gamemode },
        { "MangoHud",         HIT_SET_DEF_MH,     ui->st->config.default_mangohud },
        { "Keep in tray",     HIT_SET_KEEP_TRAY,  ui->st->config.keep_in_tray },
    };
    for (int i = 0; i < 4; i++) {
        cr_draw_text_mid(ui->r, cr, x, y + 16.0, pw - 74.0, 12.0, false, t->fg, ALIGN_LEFT, toggles[i].lbl);
        hit_add(ui, toggles[i].hk, sw_x - 4, y + 4, 36, 24, 0, 0, CURSOR_POINTER);
        cr_draw_switch(ui->r, cr, sw_x, y + 8.5, toggles[i].on, is_hovered(ui, toggles[i].hk, 0, 0));
        y += 32.0;
    }

    /* Default Proton (quiet resting text + chevron, Specimen 03) */
    cr_draw_text_mid(ui->r, cr, x, y + 16.0, 108.0, 12.0, false, t->fg, ALIGN_LEFT, "Proton");
    char dp[140];
    format_proton_display(ui->st, ui->st->config.default_proton, dp, sizeof(dp));
    hit_add(ui, HIT_SET_DEF_PROTON, px + pw - 10 - 178, y + 2, 178, 28, 0, 0, CURSOR_POINTER);
    draw_picker_trigger(ui, cr, px + pw - 10 - 178, y + 2, 178, 28, dp,
                        is_hovered(ui, HIT_SET_DEF_PROTON, 0, 0),
                        ui->picker == PICKER_SETTINGS_PROTON, false);
    y += 36.0;

    cr_hline(cr, px + 1.0, px + pw - 1.0, y + 0.5, t->border);
    y += 8.0;

    /* Flat action rows (exact wlfm context-menu cadence — zero bordered button stacks) */
    struct { HitKind hk; const char *lbl; bool danger; bool checked; } acts[4];
    int ai = 0;
    acts[ai++] = (typeof(acts[0])){ HIT_SET_LOW_BLOAT, "Trim Steam bloat", false, ui->st->steam_low_bloat_verified };
    acts[ai++] = (typeof(acts[0])){ HIT_SET_STEAM_AUTH,
                                    store_is_signed_in(ui->sc) ? "Sign out of Steam" : "Sign in with Steam QR",
                                    false, false };
    acts[ai++] = (typeof(acts[0])){ HIT_SET_OPEN_STORE, "Open Steam", false, false };
    if (ui->st->steam_running)
        acts[ai++] = (typeof(acts[0])){ HIT_SET_SHUTDOWN_STEAM, "Shutdown Steam", true, false };

    for (int i = 0; i < ai; i++) {
        hit_add(ui, acts[i].hk, px + 5, y, pw - 10, 28, 0, 0, CURSOR_POINTER);
        bool hov = is_hovered(ui, acts[i].hk, 0, 0);
        if (hov) cr_fill_rounded(cr, px + 5, y, pw - 10, 28, t->inner_radius, t->surface_hover);
        Color lc = acts[i].danger ? t->danger : (hov ? t->fg_bright : t->fg);
        cr_draw_text_mid(ui->r, cr, px + 14, y + 14.0, pw - 42, 12.0, false, lc, ALIGN_LEFT, acts[i].lbl);
        if (acts[i].checked) {
            cr_draw_glyph(cr, GLYPH_CHECK, px + pw - 18, y + 14.0, 10.5, t->muted);
        }
        y += 28.0;
    }
}

/* ---------- Floating Pickers ---------- */

static void draw_floating_picker(UiApp *ui, cairo_t *cr) {
    if (ui->picker == PICKER_NONE) return;
    Theme *t = &ui->r->theme;

    const char *opts[24];
    bool checked[24];
    int n = 0;

    if (ui->picker == PICKER_SORT) {
        opts[0] = "Recent";   checked[0] = (ui->st->config.sort_mode == SORT_RECENT);
        opts[1] = "Name";     checked[1] = (ui->st->config.sort_mode == SORT_NAME);
        opts[2] = "Playtime"; checked[2] = (ui->st->config.sort_mode == SORT_PLAYTIME);
        opts[3] = "Size";     checked[3] = (ui->st->config.sort_mode == SORT_SIZE);
        n = 4;
    } else if (ui->picker == PICKER_WL_SORT) {
        opts[0] = "On Sale";    checked[0] = (ui->wl_sort == WL_SORT_ON_SALE);
        opts[1] = "Discount %"; checked[1] = (ui->wl_sort == WL_SORT_DISCOUNT);
        opts[2] = "Price";      checked[2] = (ui->wl_sort == WL_SORT_PRICE);
        opts[3] = "Added";      checked[3] = (ui->wl_sort == WL_SORT_ADDED);
        opts[4] = "Name";       checked[4] = (ui->wl_sort == WL_SORT_NAME);
        n = 5;
    } else if (ui->picker == PICKER_LAUNCH_MODE) {
        Game *g = steam_find_game(ui->st, ui->cur.appid);
        opts[0] = "Steam Silent"; checked[0] = (!g || g->launch_mode == LAUNCH_STEAM_SILENT);
        opts[1] = "Direct";       checked[1] = (g && g->launch_mode == LAUNCH_DIRECT);
        n = 2;
    } else if (ui->picker == PICKER_STORE_GENRE) {
        size_t nc = store_category_count();
        for (size_t i = 0; i < nc && n < 24; i++) {
            const StoreCategory *c = store_category_get(i);
            opts[n] = c->name;
            checked[n] = (ui->store_q.tagid == c->tagid);
            n++;
        }
    } else if (ui->picker == PICKER_STORE_SORT) {
        opts[0] = "Top Sellers"; checked[0] = (ui->store_q.sort == STORE_SORT_TOP_SELLERS);
        opts[1] = "Popular";     checked[1] = (ui->store_q.sort == STORE_SORT_POPULAR);
        opts[2] = "Top Rated";   checked[2] = (ui->store_q.sort == STORE_SORT_TOP_RATED);
        opts[3] = "Trending";    checked[3] = (ui->store_q.sort == STORE_SORT_TRENDING);
        opts[4] = "Newest";      checked[4] = (ui->store_q.sort == STORE_SORT_NEWEST);
        n = 5;
    } else if (ui->picker == PICKER_STORE_PRICE) {
        opts[0] = "Any price";  checked[0] = (ui->store_q.price == STORE_PRICE_ANY);
        opts[1] = "On Sale";    checked[1] = (ui->store_q.price == STORE_PRICE_ON_SALE);
        opts[2] = "50%+ Off";   checked[2] = (ui->store_q.price == STORE_PRICE_50_OFF);
        opts[3] = "Under R$50"; checked[3] = (ui->store_q.price == STORE_PRICE_UNDER_50);
        opts[4] = "Free";       checked[4] = (ui->store_q.price == STORE_PRICE_FREE);
        n = 5;
    } else if (ui->picker == PICKER_GAME_COLLECTIONS) {
        for (size_t i = 0; i < ui->st->col_count && n < 24; i++) {
            opts[n] = ui->st->collections[i].name;
            checked[n] = steam_game_in_collection(&ui->st->collections[i], ui->cur.appid);
            n++;
        }
        if (n == 0) { ui->picker = PICKER_NONE; return; }
    } else {
        const char *cur_p = "";
        if (ui->picker == PICKER_DETAIL_PROTON) {
            Game *g = steam_find_game(ui->st, ui->cur.appid);
            if (g) cur_p = g->proton_name;
        } else if (ui->picker == PICKER_SETTINGS_PROTON) {
            cur_p = ui->st->config.default_proton;
        } else if (ui->picker == PICKER_MODAL_PROTON) {
            cur_p = ui->modal_proton;
        }
        opts[n] = "Auto"; checked[n] = (cur_p[0] == '\0'); n++;
        if (ui->picker != PICKER_SETTINGS_PROTON) {
            opts[n] = "Native Linux"; checked[n] = (strcasecmp(cur_p, "Native") == 0); n++;
        }
        for (size_t i = 0; i < ui->st->proton_count && n < 24; i++) {
            opts[n] = ui->st->protons[i].name;
            checked[n] = (strcasecmp(cur_p, ui->st->protons[i].name) == 0);
            n++;
        }
    }

    double row_h = 28.0;
    double ph = (double)n * row_h + 12.0;
    double pw = ui->picker_w > 140.0 ? ui->picker_w : 168.0;
    for (int i = 0; i < n; i++) {
        double need = cr_text_width(ui->r, cr, 12.0, checked[i], opts[i]) + 46.0;
        if (need > pw) pw = need;
    }
    double px = ui->picker_x;
    double py = ui->picker_y;
    if (px + pw > ui->lw - 8.0) px = ui->lw - pw - 8.0;
    if (py + ph > ui->lh - 8.0) py = ui->picker_y - ph - 34.0;
    if (py < 8.0) py = 8.0;

    cr_fill_rounded(cr, px, py, pw, ph, 8.0, t->bg);
    cr_stroke_rounded(cr, px, py, pw, ph, 8.0, 1.0, t->border);

    for (int i = 0; i < n; i++) {
        double ry = py + 6.0 + (double)i * row_h;
        hit_add(ui, HIT_PICKER_OPTION, px + 5.0, ry, pw - 10.0, row_h, (uint32_t)ui->picker, i, CURSOR_POINTER);
        bool hov = is_hovered(ui, HIT_PICKER_OPTION, (uint32_t)ui->picker, i);
        if (hov) cr_fill_rounded(cr, px + 5.0, ry, pw - 10.0, row_h, t->inner_radius, t->surface_hover);
        if (checked[i]) {
            cr_set_color(cr, t->fg_bright);
            cairo_arc(cr, px + 16.0, ry + row_h * 0.5, 2.5, 0, 2 * M_PI);
            cairo_fill(cr);
        }
        cr_draw_text_mid(ui->r, cr, px + 28.0, ry + row_h * 0.5, pw - 38.0, 12.0, checked[i],
                         (checked[i] || hov) ? t->fg_bright : t->fg, ALIGN_LEFT, opts[i]);
    }
}

/* ---------- Context Menu ---------- */

static void draw_context_menu(UiApp *ui, cairo_t *cr) {
    if (!ui->ctx_open) return;
    Game *g = steam_find_game(ui->st, ui->ctx_appid);
    if (!g) { ui->ctx_open = false; return; }
    Theme *t = &ui->r->theme;

    struct { HitKind hk; const char *lbl; } items[5];
    int n = 0;
    items[n++] = (typeof(items[0])){ HIT_CTX_PLAY, g->is_installed ? "Play" : "Install" };
    items[n++] = (typeof(items[0])){ HIT_CTX_DETAIL, "Details" };
    items[n++] = (typeof(items[0])){ HIT_CTX_FAV, g->is_favorite ? "Unfavorite" : "Favorite" };
    if (g->is_installed && g->install_dir[0])
        items[n++] = (typeof(items[0])){ HIT_CTX_FOLDER, "Open Folder" };
    if (g->is_nonsteam && !g->from_steam_shortcuts)
        items[n++] = (typeof(items[0])){ HIT_CTX_EDIT_NS, "Edit" };

    double mw = 188.0;
    double row_h = 28.0;
    double mh = (double)n * row_h + 12.0;
    double x = ui->ctx_x;
    double y = ui->ctx_y;
    if (x + mw > ui->lw - 8.0) x = ui->lw - mw - 8.0;
    if (y + mh > ui->lh - 8.0) y = ui->lh - mh - 8.0;

    hit_add(ui, HIT_CTX_BODY, x, y, mw, mh, 0, 0, CURSOR_DEFAULT);
    cr_fill_rounded(cr, x, y, mw, mh, 8.0, t->bg);
    cr_stroke_rounded(cr, x, y, mw, mh, 8.0, 1.0, t->border);

    for (int i = 0; i < n; i++) {
        double ry = y + 6.0 + (double)i * row_h;
        hit_add(ui, items[i].hk, x + 5, ry, mw - 10, row_h, g->appid, i, CURSOR_POINTER);
        bool hov = is_hovered(ui, items[i].hk, g->appid, i);
        if (hov) cr_fill_rounded(cr, x + 5, ry, mw - 10, row_h, t->inner_radius, t->surface_hover);
        cr_draw_text_mid(ui->r, cr, x + 14, ry + row_h * 0.5, mw - 28, 12.0, false, hov ? t->fg_bright : t->fg, ALIGN_LEFT, items[i].lbl);
    }
}

/* ---------- Modals (Solid #09090b + 1px #27272a Hairline, Zero Scrim) ---------- */

static void draw_modal(UiApp *ui, cairo_t *cr) {
    if (ui->modal == MODAL_NONE) return;
    Theme *t = &ui->r->theme;

    if (ui->modal == MODAL_SHOT_PREVIEW) {
        const StoreDetail *sd = store_get_detail(ui->sc);
        if (!sd || sd->shot_count <= 0) { ui->modal = MODAL_NONE; return; }
        int idx = ui->preview_shot_idx;
        if (idx < 0) idx = 0;
        if (idx >= sd->shot_count) idx = sd->shot_count - 1;
        double max_w = ui->lw - 140.0, max_h = ui->lh - 110.0;
        double sw = max_w, sh = floor(sw * 9.0 / 16.0);
        if (sh > max_h) { sh = max_h; sw = floor(sh * 16.0 / 9.0); }
        double sx = floor((ui->lw - sw) * 0.5), sy = floor((ui->lh - sh) * 0.5);

        hit_add(ui, HIT_MODAL_BODY, sx, sy, sw, sh, 0, 0, CURSOR_DEFAULT);
        int pw = (int)lround(sw * ui->scale), ph = (int)lround(sh * ui->scale);
        cairo_surface_t *img = fetch_cover(ui, sd->screenshots[idx], pw, ph);
        cr_draw_poster(ui->r, cr, img, sx, sy, sw, sh, 8.0, ui->scale, "Loading screenshot...");
        cr_stroke_rounded(cr, sx, sy, sw, sh, 8.0, 1.0, t->border);

        if (sd->shot_count > 1) {
            hit_add(ui, HIT_SHOT_PREV, sx - 44, sy + sh * 0.5 - 18, 34, 36, 0, 0, CURSOR_POINTER);
            hit_add(ui, HIT_SHOT_NEXT, sx + sw + 10, sy + sh * 0.5 - 18, 34, 36, 0, 0, CURSOR_POINTER);
            bool hp = is_hovered(ui, HIT_SHOT_PREV, 0, 0);
            bool hn = is_hovered(ui, HIT_SHOT_NEXT, 0, 0);
            cr_fill_rounded(cr, sx - 44, sy + sh * 0.5 - 18, 34, 36, 6, hp ? t->surface_hover : t->bg);
            cr_stroke_rounded(cr, sx - 44, sy + sh * 0.5 - 18, 34, 36, 6, 1.0, t->border);
            cr_draw_glyph(cr, GLYPH_BACK, sx - 27, sy + sh * 0.5, 13, t->fg_bright);
            cr_fill_rounded(cr, sx + sw + 10, sy + sh * 0.5 - 18, 34, 36, 6, hn ? t->surface_hover : t->bg);
            cr_stroke_rounded(cr, sx + sw + 10, sy + sh * 0.5 - 18, 34, 36, 6, 1.0, t->border);
            cr_draw_glyph(cr, GLYPH_FORWARD, sx + sw + 27, sy + sh * 0.5, 13, t->fg_bright);
            char cnt_s[24];
            snprintf(cnt_s, sizeof(cnt_s), "%d / %d", idx + 1, sd->shot_count);
            double cw_b = 58.0;
            cr_fill_rounded(cr, sx + (sw - cw_b) * 0.5, sy + sh + 8.0, cw_b, 24.0, 6.0, t->bg);
            cr_stroke_rounded(cr, sx + (sw - cw_b) * 0.5, sy + sh + 8.0, cw_b, 24.0, 6.0, 1.0, t->border);
            cr_draw_text_mid(ui->r, cr, sx + (sw - cw_b) * 0.5, sy + sh + 20.0, cw_b, 11.0, false, t->muted, ALIGN_CENTER, cnt_s);
        }
        return;
    }

    if (ui->modal == MODAL_STEAM_QR) {
        double mw = 316.0, mh = 340.0;
        double mx = floor((ui->lw - mw) * 0.5);
        double my = floor((ui->lh - mh) * 0.5);
        hit_add(ui, HIT_MODAL_BODY, mx, my, mw, mh, 0, 0, CURSOR_DEFAULT);
        cr_fill_rounded(cr, mx, my, mw, mh, t->popover_radius, t->bg);
        cr_stroke_rounded(cr, mx, my, mw, mh, t->popover_radius, 1.0, t->border);

        cr_draw_text_mid(ui->r, cr, mx + 18, my + 22, mw - 56, 13.5, true, t->fg_bright, ALIGN_LEFT,
                         "Steam Sign In");
        hit_add(ui, HIT_MODAL_CANCEL, mx + mw - 34, my + 10, 24, 24, 0, 0, CURSOR_POINTER);
        bool hc = is_hovered(ui, HIT_MODAL_CANCEL, 0, 0);
        if (hc) cr_fill_rounded(cr, mx + mw - 34, my + 10, 24, 24, t->inner_radius, t->surface_hover);
        cr_draw_glyph(cr, GLYPH_CLOSE, mx + mw - 22, my + 22, 10.0, hc ? t->fg_bright : t->muted);
        cr_hline(cr, mx + 1, mx + mw - 1, my + 42, t->border);

        double box = 204.0;
        double qx = floor(mx + (mw - box) * 0.5);
        double qy = my + 62.0;
        const char *qurl = store_qr_url(ui->sc);
        QrCode qr;
        if (qurl && *qurl && qr_encode_text(qurl, &qr)) {
            cr_fill_rounded(cr, qx, qy, box, box, 8.0, (Color){0.98, 0.98, 0.98, 1.0});
            double pad_q = 14.0;
            double cell = floor((box - pad_q * 2.0) / (double)qr.size);
            double draw_sz = cell * (double)qr.size;
            double ox = floor(qx + (box - draw_sz) * 0.5);
            double oy = floor(qy + (box - draw_sz) * 0.5);
            cr_set_color(cr, t->bg);
            for (int r = 0; r < qr.size; r++) {
                for (int c = 0; c < qr.size; c++) {
                    if (qr_get(&qr, c, r)) {
                        cairo_rectangle(cr, ox + c * cell, oy + r * cell, cell, cell);
                    }
                }
            }
            cairo_fill(cr);
        } else {
            cr_fill_rounded(cr, qx, qy, box, box, 8.0, t->bg);
            cr_stroke_rounded(cr, qx, qy, box, box, 8.0, 1.0, t->border);
            cr_draw_text_mid(ui->r, cr, qx, qy + box * 0.5, box, 11.5, false, t->muted, ALIGN_CENTER, "Generating QR...");
        }

        const char *st = store_qr_status(ui->sc);
        cr_draw_text_mid(ui->r, cr, mx + 18, qy + box + 28.0, mw - 36, 11.5, false,
                         t->muted, ALIGN_CENTER, st[0] ? st : "Scan with Steam Mobile");
        return;
    }

    if (ui->modal == MODAL_GAME_PROPS) {
        Game *g = steam_find_game(ui->st, ui->cur.appid);
        if (!g) { ui->modal = MODAL_NONE; return; }
        load_detail_if_needed(ui);

        bool is_direct = (g->is_nonsteam || g->launch_mode == LAUNCH_DIRECT);
        bool has_storage = g->is_installed && g->install_dir[0];
        int storage_rows = has_storage ? 1 : 0;
        if (has_storage && ui->detail.compatdata_bytes > 0) storage_rows++;
        if (has_storage && !g->is_nonsteam && ui->detail.shadercache_bytes > 0) storage_rows++;

        double launch_h = is_direct ? (24.0 + (g->is_nonsteam ? 0.0 : 32.0) + 32.0 + 34.0 + 38.0) : (24.0 + 32.0 + 32.0);
        double storage_h = has_storage ? (24.0 + (double)storage_rows * 30.0) : 0.0;
        double info_h = 24.0 + 3.0 * 28.0;
        double hdr_h = 46.0;
        double ftr_h = 46.0;

        double mw = 528.0;
        double mh = hdr_h + launch_h + storage_h + info_h + ftr_h;
        double mx = floor((ui->lw - mw) * 0.5);
        double my = floor((ui->lh - mh) * 0.62);
        if (my < TOPBAR_H + 16.0) my = TOPBAR_H + 16.0;
        if (my + mh > ui->lh - 16.0) my = ui->lh - mh - 16.0;

        hit_add(ui, HIT_MODAL_BODY, mx, my, mw, mh, 0, 0, CURSOR_DEFAULT);
        cr_fill_rounded(cr, mx, my, mw, mh, t->popover_radius, t->bg);
        cr_stroke_rounded(cr, mx, my, mw, mh, t->popover_radius, 1.0, t->border);

        /* Header */
        double pad_x = 20.0;
        double x0 = mx + pad_x;
        double x1 = mx + mw - pad_x;
        cr_draw_text_mid(ui->r, cr, x0, my + hdr_h * 0.5, mw - 70.0, 13.5, true, t->fg_bright, ALIGN_LEFT, g->name);
        hit_add(ui, HIT_MODAL_CANCEL, mx + mw - 36.0, my + 11.0, 24.0, 24.0, 0, 0, CURSOR_POINTER);
        bool hc = is_hovered(ui, HIT_MODAL_CANCEL, 0, 0);
        if (hc) cr_fill_rounded(cr, mx + mw - 36.0, my + 11.0, 24.0, 24.0, t->inner_radius, t->surface_hover);
        cr_draw_glyph(cr, GLYPH_CLOSE, mx + mw - 24.0, my + 23.0, 10.0, hc ? t->fg_bright : t->muted);
        cr_hline(cr, mx + 1.0, mx + mw - 1.0, my + hdr_h - 0.5, t->border);

        double y = my + hdr_h + 12.0;
        double key_w = 128.0;
        double val_x = x0 + key_w;

        /* Section 1: Launch */
        if (!g->is_nonsteam) {
            const char *mode_val = is_direct ? "Direct" : "Steam Silent";
            cr_draw_text_mid(ui->r, cr, x0, y + 14.0, key_w, 12.0, false, t->muted, ALIGN_LEFT, "Launch mode");
            hit_add(ui, HIT_DETAIL_MODE_PICKER, x1 - 156.0, y, 156.0, 28.0, g->appid, 0, CURSOR_POINTER);
            draw_picker_trigger(ui, cr, x1 - 156.0, y, 156.0, 28.0, mode_val,
                                is_hovered(ui, HIT_DETAIL_MODE_PICKER, g->appid, 0),
                                ui->picker == PICKER_LAUNCH_MODE, false);
            y += 32.0;
        }
        if (!is_direct) {
            cr_draw_text_mid(ui->r, cr, x0, y + 14.0, 220.0, 12.0, false, t->muted, ALIGN_LEFT, "Auto-close Steam");
            hit_add(ui, HIT_DETAIL_TOGGLE_AC, x1 - 34.0, y + 2.0, 36.0, 24.0, g->appid, 0, CURSOR_POINTER);
            cr_draw_switch(ui->r, cr, x1 - 30.0, y + 6.5, g->auto_close_steam,
                           is_hovered(ui, HIT_DETAIL_TOGGLE_AC, g->appid, 0));
            y += 32.0;
        } else {
            char pdisp[160];
            format_proton_display(ui->st, g->proton_name, pdisp, sizeof(pdisp));
            cr_draw_text_mid(ui->r, cr, x0, y + 14.0, key_w, 12.0, false, t->muted, ALIGN_LEFT, "Proton");
            hit_add(ui, HIT_DETAIL_PROTON_PICKER, x1 - 240.0, y, 240.0, 28.0, g->appid, 0, CURSOR_POINTER);
            draw_picker_trigger(ui, cr, x1 - 240.0, y, 240.0, 28.0, pdisp,
                                is_hovered(ui, HIT_DETAIL_PROTON_PICKER, g->appid, 0),
                                ui->picker == PICKER_DETAIL_PROTON, false);
            y += 32.0;

            cr_draw_text_mid(ui->r, cr, x0, y + 14.0, 96.0, 12.0, false, t->muted, ALIGN_LEFT, "Wrappers");
            double wx = x1;
            wx -= 30.0;
            if (ui->st->has_gamescope) hit_add(ui, HIT_DETAIL_TOGGLE_GS, wx - 4, y + 2, 36, 24, g->appid, 0, CURSOR_POINTER);
            cr_draw_switch(ui->r, cr, wx, y + 6.5, g->use_gamescope && ui->st->has_gamescope,
                           is_hovered(ui, HIT_DETAIL_TOGGLE_GS, g->appid, 0));
            wx -= 72.0;
            cr_draw_text_mid(ui->r, cr, wx, y + 14.0, 68.0, 11.0, false, ui->st->has_gamescope ? t->fg : t->dim, ALIGN_RIGHT, "Gamescope");
            wx -= (14.0 + 30.0);
            if (ui->st->has_mangohud) hit_add(ui, HIT_DETAIL_TOGGLE_MH, wx - 4, y + 2, 36, 24, g->appid, 0, CURSOR_POINTER);
            cr_draw_switch(ui->r, cr, wx, y + 6.5, g->use_mangohud && ui->st->has_mangohud,
                           is_hovered(ui, HIT_DETAIL_TOGGLE_MH, g->appid, 0));
            wx -= 68.0;
            cr_draw_text_mid(ui->r, cr, wx, y + 14.0, 64.0, 11.0, false, ui->st->has_mangohud ? t->fg : t->dim, ALIGN_RIGHT, "MangoHud");
            wx -= (14.0 + 30.0);
            if (ui->st->has_gamemode) hit_add(ui, HIT_DETAIL_TOGGLE_GM, wx - 4, y + 2, 36, 24, g->appid, 0, CURSOR_POINTER);
            cr_draw_switch(ui->r, cr, wx, y + 6.5, g->use_gamemode && ui->st->has_gamemode,
                           is_hovered(ui, HIT_DETAIL_TOGGLE_GM, g->appid, 0));
            wx -= 68.0;
            cr_draw_text_mid(ui->r, cr, wx, y + 14.0, 64.0, 11.0, false, ui->st->has_gamemode ? t->fg : t->dim, ALIGN_RIGHT, "GameMode");
            y += 34.0;

            cr_draw_text_mid(ui->r, cr, x0, y + 14.0, key_w, 12.0, false, t->muted, ALIGN_LEFT, "Arguments");
            double aw = x1 - val_x;
            hit_add(ui, HIT_DETAIL_ARGS_BOX, val_x, y, aw, 28.0, g->appid, 0, CURSOR_TEXT);
            te_draw(&ui->te_detail_args, ui->r, cr, val_x, y, aw, 28.0, 11.5,
                    ui->focus == FOCUS_DETAIL_ARGS, "ENV=VAL %command% --args");
            y += 38.0;
        }
        y += 12.0;

        /* Section 2: Storage (installed only) */
        if (has_storage) {
            cr_hline(cr, mx + 1.0, mx + mw - 1.0, y - 0.5, t->border);
            y += 12.0;
            double act_w = 50.0;
            double vw = x1 - val_x - act_w - 8.0;
            char short_dir[PATH_MAX];
            format_short_steam_path(g->install_dir, short_dir, sizeof(short_dir));

            cr_draw_text_mid(ui->r, cr, x0, y + 13.0, key_w, 12.0, false, t->muted, ALIGN_LEFT, "Install");
            cr_draw_text_mid(ui->r, cr, val_x, y + 13.0, vw, 12.0, false, t->fg, ALIGN_LEFT, short_dir);
            hit_add(ui, HIT_DETAIL_OPEN_DIR, x1 - act_w + 8.0, y, act_w, 26.0, g->appid, 1, CURSOR_POINTER);
            bool ho = is_hovered(ui, HIT_DETAIL_OPEN_DIR, g->appid, 1);
            if (ho) cr_fill_rounded(cr, x1 - act_w + 8.0, y, act_w, 26.0, t->inner_radius, t->surface_hover);
            cr_draw_text_mid(ui->r, cr, x1 - act_w + 8.0, y + 13.0, act_w, 11.5, false,
                             ho ? t->fg_bright : t->muted, ALIGN_CENTER, "Open");
            y += 30.0;

            if (ui->detail.compatdata_bytes > 0) {
                char pfx_sz[32];
                fmt_bytes(ui->detail.compatdata_bytes, pfx_sz, sizeof(pfx_sz));
                cr_draw_text_mid(ui->r, cr, x0, y + 13.0, key_w, 12.0, false, t->muted, ALIGN_LEFT, "Proton prefix");
                cr_draw_text_mid(ui->r, cr, val_x, y + 13.0, vw, 12.0, false, t->fg, ALIGN_LEFT, pfx_sz);
                hit_add(ui, HIT_DETAIL_OPEN_PFX, x1 - act_w + 8.0, y, act_w, 26.0, g->appid, 0, CURSOR_POINTER);
                bool hp = is_hovered(ui, HIT_DETAIL_OPEN_PFX, g->appid, 0);
                if (hp) cr_fill_rounded(cr, x1 - act_w + 8.0, y, act_w, 26.0, t->inner_radius, t->surface_hover);
                cr_draw_text_mid(ui->r, cr, x1 - act_w + 8.0, y + 13.0, act_w, 11.5, false,
                                 hp ? t->fg_bright : t->muted, ALIGN_CENTER, "Open");
                y += 30.0;
            }

            if (!g->is_nonsteam && ui->detail.shadercache_bytes > 0) {
                char sh_sz[32];
                fmt_bytes(ui->detail.shadercache_bytes, sh_sz, sizeof(sh_sz));
                cr_draw_text_mid(ui->r, cr, x0, y + 13.0, key_w, 12.0, false, t->muted, ALIGN_LEFT, "Shader cache");
                cr_draw_text_mid(ui->r, cr, val_x, y + 13.0, vw, 12.0, false, t->fg, ALIGN_LEFT, sh_sz);
                hit_add(ui, HIT_DETAIL_CLEAR_SHADER, x1 - act_w + 8.0, y, act_w, 26.0, g->appid, 0, CURSOR_POINTER);
                bool hcl = is_hovered(ui, HIT_DETAIL_CLEAR_SHADER, g->appid, 0);
                if (hcl) cr_fill_rounded(cr, x1 - act_w + 8.0, y, act_w, 26.0, t->inner_radius, t->surface_hover);
                cr_draw_text_mid(ui->r, cr, x1 - act_w + 8.0, y + 13.0, act_w, 11.5, false,
                                 hcl ? t->fg_bright : t->muted, ALIGN_CENTER, "Clear");
                y += 30.0;
            }
            y += 12.0;
        }

        /* Section 3: Info (AppID, Runtime, Collections) */
        cr_hline(cr, mx + 1.0, mx + mw - 1.0, y - 0.5, t->border);
        y += 12.0;

        char aid_s[32];
        snprintf(aid_s, sizeof(aid_s), "%u", g->appid);
        cr_draw_text_mid(ui->r, cr, x0, y + 12.0, key_w, 12.0, false, t->muted, ALIGN_LEFT, "AppID");
        cr_draw_text_mid(ui->r, cr, val_x, y + 12.0, x1 - val_x, 12.0, false, t->fg, ALIGN_LEFT, aid_s);
        y += 28.0;

        const char *rt_str = g->is_linux_native ? "Linux Native" : "Proton";
        cr_draw_text_mid(ui->r, cr, x0, y + 12.0, key_w, 12.0, false, t->muted, ALIGN_LEFT, "Runtime");
        cr_draw_text_mid(ui->r, cr, val_x, y + 12.0, x1 - val_x, 12.0, false, t->fg, ALIGN_LEFT, rt_str);
        y += 28.0;

        char cols_str[192] = "None";
        size_t cp = 0;
        for (size_t ci = 0; ci < ui->st->col_count; ci++) {
            if (!steam_game_in_collection(&ui->st->collections[ci], g->appid)) continue;
            if (cp > 0 && cp + 2 < sizeof(cols_str)) { memcpy(cols_str + cp, ", ", 2); cp += 2; }
            size_t nl = strlen(ui->st->collections[ci].name);
            if (cp + nl >= sizeof(cols_str)) break;
            memcpy(cols_str + cp, ui->st->collections[ci].name, nl);
            cp += nl;
            cols_str[cp] = '\0';
        }
        cr_draw_text_mid(ui->r, cr, x0, y + 12.0, key_w, 12.0, false, t->muted, ALIGN_LEFT, "Collections");
        cr_draw_text_mid(ui->r, cr, val_x, y + 12.0, x1 - val_x - 58.0, 12.0, false,
                         cp > 0 ? t->fg : t->muted, ALIGN_LEFT, cols_str);
        if (ui->st->col_count > 0) {
            hit_add(ui, HIT_PROPS_COL_EDIT, x1 - 42.0, y - 1.0, 50.0, 26.0, g->appid, 0, CURSOR_POINTER);
            bool he = is_hovered(ui, HIT_PROPS_COL_EDIT, g->appid, 0);
            if (he) cr_fill_rounded(cr, x1 - 42.0, y - 1.0, 50.0, 26.0, t->inner_radius, t->surface_hover);
            cr_draw_text_mid(ui->r, cr, x1 - 42.0, y + 12.0, 50.0, 11.5, false,
                             he ? t->fg_bright : t->muted, ALIGN_CENTER, "Edit");
        }
        y += 28.0 + 12.0;

        /* Footer: Verify Files (left) · Uninstall (right, 2-step inline confirm) */
        cr_hline(cr, mx + 1.0, mx + mw - 1.0, y - 0.5, t->border);
        double fmid = y + ftr_h * 0.5;
        if (!g->is_nonsteam && g->is_installed) {
            double vw_btn = cr_text_width(ui->r, cr, 12.0, false, "Verify Files") + 16.0;
            hit_add(ui, HIT_DETAIL_VERIFY, x0 - 8.0, y + 10.0, vw_btn, 26.0, g->appid, 0, CURSOR_POINTER);
            bool hv = is_hovered(ui, HIT_DETAIL_VERIFY, g->appid, 0);
            if (hv) cr_fill_rounded(cr, x0 - 8.0, y + 10.0, vw_btn, 26.0, t->inner_radius, t->surface_hover);
            cr_draw_text_mid(ui->r, cr, x0, fmid, vw_btn, 12.0, false, hv ? t->fg_bright : t->muted, ALIGN_LEFT, "Verify Files");

            const char *ulbl = ui->uninstall_armed ? "Confirm Uninstall" : "Uninstall";
            double uw = cr_text_width(ui->r, cr, 12.0, ui->uninstall_armed, ulbl) + 16.0;
            hit_add(ui, HIT_DETAIL_UNINSTALL, x1 - uw + 8.0, y + 10.0, uw, 26.0, g->appid, 0, CURSOR_POINTER);
            bool hu = is_hovered(ui, HIT_DETAIL_UNINSTALL, g->appid, 0);
            if (hu || ui->uninstall_armed) cr_fill_rounded(cr, x1 - uw + 8.0, y + 10.0, uw, 26.0, t->inner_radius, t->surface_hover);
            cr_draw_text_mid(ui->r, cr, x1 - uw + 8.0, fmid, uw, 12.0, ui->uninstall_armed,
                             (ui->uninstall_armed || hu) ? t->danger : t->muted, ALIGN_CENTER, ulbl);
        } else if (!g->is_nonsteam) {
            double iw_btn = cr_text_width(ui->r, cr, 12.0, false, "Install Game") + 16.0;
            hit_add(ui, HIT_DETAIL_PRIMARY, x0 - 8.0, y + 10.0, iw_btn, 26.0, g->appid, 0, CURSOR_POINTER);
            bool hi = is_hovered(ui, HIT_DETAIL_PRIMARY, g->appid, 0);
            if (hi) cr_fill_rounded(cr, x0 - 8.0, y + 10.0, iw_btn, 26.0, t->inner_radius, t->surface_hover);
            cr_draw_text_mid(ui->r, cr, x0, fmid, iw_btn, 12.0, false, hi ? t->fg_bright : t->muted, ALIGN_LEFT, "Install Game");
        }
        return;
    }

    if (ui->modal == MODAL_NEW_COLLECTION) {
        double mw = 340.0, mh = 148.0;
        double mx = floor((ui->lw - mw) * 0.5);
        double my = floor((ui->lh - mh) * 0.5);

        hit_add(ui, HIT_MODAL_BODY, mx, my, mw, mh, 0, 0, CURSOR_DEFAULT);
        cr_fill_rounded(cr, mx, my, mw, mh, t->popover_radius, t->bg);
        cr_stroke_rounded(cr, mx, my, mw, mh, t->popover_radius, 1.0, t->border);

        cr_draw_text(ui->r, cr, mx + 18, my + 16, mw - 36, 14.0, true, t->fg_bright, ALIGN_LEFT, "New Collection");
        hit_add(ui, HIT_MODAL_FIELD, mx + 18, my + 48, mw - 36, 32, FOCUS_COL_NAME, 0, CURSOR_TEXT);
        te_draw(&ui->te_col_name, ui->r, cr, mx + 18, my + 48, mw - 36, 32, 12.0,
                ui->focus == FOCUS_COL_NAME, "Collection name");

        hit_add(ui, HIT_MODAL_CANCEL, mx + mw - 188, my + mh - 46, 80, 30, 0, 0, CURSOR_POINTER);
        draw_button(ui, cr, mx + mw - 188, my + mh - 46, 80, 30, "Cancel", GLYPH_CLOSE, false, false, false,
                    is_hovered(ui, HIT_MODAL_CANCEL, 0, 0), false);
        hit_add(ui, HIT_MODAL_SAVE, mx + mw - 98, my + mh - 46, 80, 30, 0, 0, CURSOR_POINTER);
        draw_button(ui, cr, mx + mw - 98, my + mh - 46, 80, 30, "Create", GLYPH_CHECK, false, true, false,
                    is_hovered(ui, HIT_MODAL_SAVE, 0, 0), false);
        return;
    }

    /* MODAL_NONSTEAM */
    double mw = 480.0, mh = 436.0;
    double mx = floor((ui->lw - mw) * 0.5);
    double my = floor((ui->lh - mh) * 0.5);
    double x = mx + 20.0, iw = mw - 40.0;

    hit_add(ui, HIT_MODAL_BODY, mx, my, mw, mh, 0, 0, CURSOR_DEFAULT);
    cr_fill_rounded(cr, mx, my, mw, mh, t->popover_radius, t->bg);
    cr_stroke_rounded(cr, mx, my, mw, mh, t->popover_radius, 1.0, t->border);

    double y = my + 18.0;
    cr_draw_text(ui->r, cr, x, y, iw, 15.0, true, t->fg_bright, ALIGN_LEFT,
                 ui->modal_edit_appid ? "Edit Non-Steam Game" : "Add Non-Steam Game");
    y += 28.0;

    cr_draw_text(ui->r, cr, x, y, iw, 10.5, false, t->muted, ALIGN_LEFT, "Game Name");
    y += 16.0;
    hit_add(ui, HIT_MODAL_FIELD, x, y, iw, 30, FOCUS_NS_NAME, 0, CURSOR_TEXT);
    te_draw(&ui->te_ns_name, ui->r, cr, x, y, iw, 30, 11.5, ui->focus == FOCUS_NS_NAME, "e.g. Celeste");
    y += 40.0;

    cr_draw_text(ui->r, cr, x, y, iw, 10.5, false, t->muted, ALIGN_LEFT, "Executable Path (.exe or Linux binary)");
    y += 16.0;
    hit_add(ui, HIT_MODAL_FIELD, x, y, iw, 30, FOCUS_NS_EXE, 0, CURSOR_TEXT);
    te_draw(&ui->te_ns_exe, ui->r, cr, x, y, iw, 30, 11.5, ui->focus == FOCUS_NS_EXE, "/home/gabs/Games/Game/Game.exe");
    y += 40.0;

    cr_draw_text(ui->r, cr, x, y, iw, 10.5, false, t->muted, ALIGN_LEFT, "Working Directory (optional)");
    y += 16.0;
    hit_add(ui, HIT_MODAL_FIELD, x, y, iw, 30, FOCUS_NS_WD, 0, CURSOR_TEXT);
    te_draw(&ui->te_ns_wd, ui->r, cr, x, y, iw, 30, 11.5, ui->focus == FOCUS_NS_WD, "Defaults to executable folder");
    y += 40.0;

    cr_draw_text(ui->r, cr, x, y, iw, 10.5, false, t->muted, ALIGN_LEFT, "Launch Arguments (optional)");
    y += 16.0;
    hit_add(ui, HIT_MODAL_FIELD, x, y, iw, 30, FOCUS_NS_ARGS, 0, CURSOR_TEXT);
    te_draw(&ui->te_ns_args, ui->r, cr, x, y, iw, 30, 11.5, ui->focus == FOCUS_NS_ARGS, "e.g. DXVK_HUD=fps %command%");
    y += 42.0;

    /* Proton picker */
    cr_draw_text_mid(ui->r, cr, x, y + 14.0, 140.0, 12.0, false, t->fg, ALIGN_LEFT, "Proton / Runtime");
    char mp[140];
    format_proton_display(ui->st, ui->modal_proton, mp, sizeof(mp));
    hit_add(ui, HIT_MODAL_PROTON_PICKER, x + iw - 230.0, y, 230.0, 28.0, 0, 0, CURSOR_POINTER);
    draw_picker_trigger(ui, cr, x + iw - 230.0, y, 230.0, 28.0, mp,
                        is_hovered(ui, HIT_MODAL_PROTON_PICKER, 0, 0),
                        ui->picker == PICKER_MODAL_PROTON, false);
    y += 42.0;

    /* Inline compact toggles */
    double tx = x;
    cr_draw_text_mid(ui->r, cr, tx, y + 9.5, 72, 11.5, false, t->muted, ALIGN_LEFT, "GameMode");
    hit_add(ui, HIT_MODAL_TOGGLE_GM, tx + 72, y - 2, 40, 24, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->r, cr, tx + 74, y + 2, ui->modal_gm, is_hovered(ui, HIT_MODAL_TOGGLE_GM, 0, 0));

    tx += 146.0;
    cr_draw_text_mid(ui->r, cr, tx, y + 9.5, 72, 11.5, false, t->muted, ALIGN_LEFT, "MangoHud");
    hit_add(ui, HIT_MODAL_TOGGLE_MH, tx + 72, y - 2, 40, 24, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->r, cr, tx + 74, y + 2, ui->modal_mh, is_hovered(ui, HIT_MODAL_TOGGLE_MH, 0, 0));

    tx += 146.0;
    cr_draw_text_mid(ui->r, cr, tx, y + 9.5, 74, 11.5, false, t->muted, ALIGN_LEFT, "Gamescope");
    hit_add(ui, HIT_MODAL_TOGGLE_GS, tx + 76, y - 2, 40, 24, 0, 0, CURSOR_POINTER);
    cr_draw_switch(ui->r, cr, tx + 78, y + 2, ui->modal_gs, is_hovered(ui, HIT_MODAL_TOGGLE_GS, 0, 0));

    /* Footer buttons */
    double fy = my + mh - 48.0;
    cr_hline(cr, mx, mx + mw, fy - 10.0, t->border);
    hit_add(ui, HIT_MODAL_CANCEL, mx + mw - 196, fy, 84, 30, 0, 0, CURSOR_POINTER);
    draw_button(ui, cr, mx + mw - 196, fy, 84, 30, "Cancel", GLYPH_CLOSE, false, false, false,
                is_hovered(ui, HIT_MODAL_CANCEL, 0, 0), false);
    hit_add(ui, HIT_MODAL_SAVE, mx + mw - 102, fy, 84, 30, 0, 0, CURSOR_POINTER);
    draw_button(ui, cr, mx + mw - 102, fy, 84, 30, "Save", GLYPH_CHECK, false, true, false,
                is_hovered(ui, HIT_MODAL_SAVE, 0, 0), false);
}

/* ---------- Toast ---------- */

static void draw_toast(UiApp *ui, cairo_t *cr) {
    if (!ui->toast_msg[0] || mono_sec() > ui->toast_until) return;
    Theme *t = &ui->r->theme;
    double tw = cr_text_width(ui->r, cr, 11.5, false, ui->toast_msg) + 28.0;
    if (tw > ui->lw - 48.0) tw = ui->lw - 48.0;
    double th = 34.0;
    double tx = ui->lw - tw - 18.0;
    double ty = ui->lh - th - 18.0;
    cr_fill_rounded(cr, tx, ty, tw, th, 8.0, t->bg);
    cr_stroke_rounded(cr, tx, ty, tw, th, 8.0, 1.0, t->border);
    cr_draw_text_mid(ui->r, cr, tx + 14.0, ty + th * 0.5, tw - 28.0, 11.5, false, t->fg_bright, ALIGN_LEFT, ui->toast_msg);
}

/* ---------- Root Draw ---------- */

static void ui_draw(UiApp *ui, cairo_t *cr, int lw, int lh, double scale) {
    ui->lw = lw;
    ui->lh = lh;
    ui->scale = scale > 0.0 ? scale : 1.0;

    hits_clear(ui);

    Theme *t = &ui->r->theme;
    cr_set_color(cr, t->bg);
    cairo_rectangle(cr, 0, 0, lw, lh);
    cairo_fill(cr);

    draw_topbar(ui, cr);
    draw_sidebar(ui, cr);

    double mx = SIDEBAR_W;
    double my = TOPBAR_H;
    double mw = lw - SIDEBAR_W;
    double mh = lh - TOPBAR_H;

    switch (ui->cur.kind) {
    case VIEW_INSTALLED:
    case VIEW_RECENT:
    case VIEW_ALL:
    case VIEW_NONSTEAM:
    case VIEW_FAVORITES:
    case VIEW_COLLECTION:
        draw_library_view(ui, cr, mx, my, mw, mh);
        break;
    case VIEW_DETAIL:
        draw_detail_view(ui, cr, mx, my, mw, mh);
        break;
    case VIEW_DOWNLOADS:
        draw_downloads_view(ui, cr, mx, my, mw, mh);
        break;
    case VIEW_STORE:
        draw_store_view(ui, cr, mx, my, mw, mh);
        break;
    case VIEW_WISHLIST:
        draw_wishlist_view(ui, cr, mx, my, mw, mh);
        break;
    case VIEW_STORE_DETAIL:
        draw_store_detail_view(ui, cr, mx, my, mw, mh);
        break;
    case VIEW_PROFILE:
        draw_profile_view(ui, cr, mx, my, mw, mh);
        break;
    }

    draw_settings_popover(ui, cr);
    draw_context_menu(ui, cr);
    draw_modal(ui, cr);
    draw_floating_picker(ui, cr);
    draw_toast(ui, cr);

    /* Re-sync hovered identity after hits are rebuilt (prevents stale hover on layout/view changes) */
    if (!ui->sync_covers && ui->ptr_inside && sync_hover(ui)) {
        request_redraw(ui);
    }
}

/* ---------- Actions ---------- */

bool ui_launch_appid(UiApp *ui, uint32_t appid) {
    Game *g = steam_find_game(ui->st, appid);
    if (!g) return false;
    if (!g->is_installed) {
        char uri[64];
        snprintf(uri, sizeof(uri), "steam://install/%u", g->appid);
        steam_uri_action(ui->st, uri, true);
        char msg[240];
        snprintf(msg, sizeof(msg), "Starting Steam install for %.180s...", g->name);
        ui_toast(ui, msg);
        return true;
    }
    if (g->is_running) {
        char err[160] = {0};
        if (steam_stop_game(ui->st, g, err, sizeof(err))) {
            ui_toast(ui, "Stopping game...");
        } else if (err[0]) {
            ui_toast(ui, err);
        }
        return true;
    }
    char err[192] = {0};
    if (steam_launch_game(ui->st, g, err, sizeof(err))) {
        char msg[256];
        if (g->is_nonsteam || g->launch_mode == LAUNCH_DIRECT)
            snprintf(msg, sizeof(msg), "Launched %.180s (Direct · 0 MiB Steam)", g->name);
        else
            snprintf(msg, sizeof(msg), "Launched %.180s (Steam Silent%s)", g->name,
                     g->auto_close_steam ? " · auto-close armed" : "");
        ui_toast(ui, msg);
        if (ui->tray) tray_sync(ui->tray, ui->st);
        request_redraw(ui);
        return true;
    }
    ui_toast(ui, err[0] ? err : "Failed to launch game");
    return false;
}

static void open_nonsteam_modal(UiApp *ui, const Game *edit) {
    ui->settings_open = false;
    ui->ctx_open = false;
    ui->picker = PICKER_NONE;
    ui->modal = MODAL_NONSTEAM;
    if (edit) {
        ui->modal_edit_appid = edit->appid;
        te_set(&ui->te_ns_name, edit->name);
        te_set(&ui->te_ns_exe, edit->nonsteam_exe);
        te_set(&ui->te_ns_wd, edit->nonsteam_workdir);
        te_set(&ui->te_ns_args, edit->launch_args);
        safe_copy(ui->modal_proton, sizeof(ui->modal_proton), edit->proton_name);
        ui->modal_gm = edit->use_gamemode;
        ui->modal_mh = edit->use_mangohud;
        ui->modal_gs = edit->use_gamescope;
    } else {
        ui->modal_edit_appid = 0;
        te_clear(&ui->te_ns_name);
        te_clear(&ui->te_ns_exe);
        te_clear(&ui->te_ns_wd);
        te_clear(&ui->te_ns_args);
        ui->modal_proton[0] = '\0';
        ui->modal_gm = ui->st->config.default_gamemode;
        ui->modal_mh = ui->st->config.default_mangohud;
        ui->modal_gs = ui->st->config.default_gamescope;
    }
    ui->focus = FOCUS_NS_NAME;
    request_redraw(ui);
}

static void apply_picker_choice(UiApp *ui, PickerKind pk, int idx) {
    if (pk == PICKER_SORT && idx >= 0 && idx <= 3) {
        ui->st->config.sort_mode = (SortMode)idx;
        steam_save_config(ui->st);
        ui->list_dirty = true;
    } else if (pk == PICKER_WL_SORT && idx >= 0 && idx <= 4) {
        ui->wl_sort = (WishlistSort)idx;
        ui->main_scroll = 0.0;
    } else if (pk == PICKER_LAUNCH_MODE) {
        Game *g = steam_find_game(ui->st, ui->cur.appid);
        if (g && !g->is_nonsteam) {
            g->launch_mode = (idx == 1) ? LAUNCH_DIRECT : LAUNCH_STEAM_SILENT;
            g->has_override = true;
            steam_save_config(ui->st);
            ui->detail_loaded_appid = 0;
            load_detail_if_needed(ui);
        }
    } else if (pk == PICKER_DETAIL_PROTON) {
        Game *g = steam_find_game(ui->st, ui->cur.appid);
        if (g) {
            if (idx == 0) g->proton_name[0] = '\0';
            else if (idx == 1) safe_copy(g->proton_name, sizeof(g->proton_name), "Native");
            else if (idx - 2 < (int)ui->st->proton_count)
                safe_copy(g->proton_name, sizeof(g->proton_name), ui->st->protons[idx - 2].name);
            g->has_override = true;
            if (g->is_nonsteam && !g->from_steam_shortcuts) {
                steam_add_or_update_nonsteam(ui->st, g->appid, g->name, g->nonsteam_exe,
                                             g->nonsteam_workdir, g->proton_name, g->launch_args,
                                             g->use_gamemode, g->use_mangohud, g->use_gamescope, NULL);
            } else {
                steam_save_config(ui->st);
            }
        }
    } else if (pk == PICKER_SETTINGS_PROTON) {
        if (idx == 0) ui->st->config.default_proton[0] = '\0';
        else if (idx - 1 < (int)ui->st->proton_count)
            safe_copy(ui->st->config.default_proton, sizeof(ui->st->config.default_proton),
                      ui->st->protons[idx - 1].name);
        steam_save_config(ui->st);
    } else if (pk == PICKER_MODAL_PROTON) {
        if (idx == 0) ui->modal_proton[0] = '\0';
        else if (idx == 1) safe_copy(ui->modal_proton, sizeof(ui->modal_proton), "Native");
        else if (idx - 2 < (int)ui->st->proton_count)
            safe_copy(ui->modal_proton, sizeof(ui->modal_proton), ui->st->protons[idx - 2].name);
    } else if (pk == PICKER_STORE_GENRE) {
        const StoreCategory *c = store_category_get((size_t)idx);
        if (c) {
            ui->store_q.tagid = c->tagid;
            if (ui->store_q.tab == STORE_TAB_DISCOVER && c->tagid > 0)
                ui->store_q.tab = STORE_TAB_BROWSE;
            ui->main_scroll = 0.0;
            trigger_store_view_fetch(ui, false);
        }
    } else if (pk == PICKER_STORE_SORT && idx >= 0 && idx <= 4) {
        ui->store_q.sort = (StoreSort)idx;
        ui->main_scroll = 0.0;
        trigger_store_view_fetch(ui, false);
    } else if (pk == PICKER_STORE_PRICE && idx >= 0 && idx <= 4) {
        ui->store_q.price = (StorePriceFilter)idx;
        ui->main_scroll = 0.0;
        trigger_store_view_fetch(ui, false);
    } else if (pk == PICKER_GAME_COLLECTIONS && idx >= 0 && (size_t)idx < ui->st->col_count) {
        steam_toggle_collection(ui->st, (size_t)idx, ui->cur.appid);
        ui->list_dirty = true;
    }
    ui->picker = PICKER_NONE;
    request_redraw(ui);
}

/* ---------- Wayland Event Callbacks ---------- */

static void cb_draw(WlWin *win, cairo_t *cr, int lw, int lh, double scale, void *ud) {
    (void)win;
    ui_draw((UiApp *)ud, cr, lw, lh, scale);
}

static void cb_resize(WlWin *win, int lw, int lh, double scale, void *ud) {
    (void)win;
    UiApp *ui = ud;
    ui->lw = lw;
    ui->lh = lh;
    ui->scale = scale;
    request_redraw(ui);
}

static void cb_motion(WlWin *win, double x, double y, bool ctrl, bool shift, void *ud) {
    (void)win; (void)ctrl; (void)shift;
    UiApp *ui = ud;
    ui->ptr_x = x;
    ui->ptr_y = y;
    ui->ptr_inside = true;
    if (sync_hover(ui)) request_redraw(ui);
}

static void cb_leave(WlWin *win, void *ud) {
    UiApp *ui = ud;
    ui->ptr_inside = false;
    if (ui->hov_kind != HIT_NONE) {
        ui->hov_kind = HIT_NONE;
        ui->hov_u32 = 0;
        ui->hov_idx = 0;
        wl_win_set_cursor(win, CURSOR_DEFAULT);
        request_redraw(ui);
    }
}

static void cb_scroll(WlWin *win, double x, double y, double dy, bool is_touchpad, bool ctrl, void *ud) {
    (void)win; (void)ctrl;
    UiApp *ui = ud;
    if (ui->modal != MODAL_NONE || ui->picker != PICKER_NONE || ui->ctx_open) return;
    double step = is_touchpad ? dy * 1.4 : dy * 4.5;
    if (x < SIDEBAR_W && y > TOPBAR_H) {
        ui->sb_scroll += step;
        if (ui->sb_scroll < 0.0) ui->sb_scroll = 0.0;
        if (ui->sb_scroll > ui->sb_max_scroll) ui->sb_scroll = ui->sb_max_scroll;
    } else if (x >= SIDEBAR_W && y > TOPBAR_H) {
        ui->main_scroll += step;
        if (ui->main_scroll < 0.0) ui->main_scroll = 0.0;
        if (ui->main_scroll > ui->main_max_scroll) ui->main_scroll = ui->main_max_scroll;
    }
    request_redraw(ui);
}

static bool hit_inside_modal(const UiApp *ui, HitKind k) {
    if (k >= HIT_MODAL_BODY && k <= HIT_MODAL_SAVE) return true;
    if (ui->modal == MODAL_SHOT_PREVIEW && (k == HIT_SHOT_PREV || k == HIT_SHOT_NEXT)) return true;
    if (ui->modal == MODAL_GAME_PROPS) {
        if ((k >= HIT_DETAIL_OPEN_DIR && k <= HIT_PROPS_COL_EDIT) || k == HIT_DETAIL_PRIMARY) return true;
    }
    return false;
}

static void cb_button(WlWin *win, double x, double y, uint32_t button, bool pressed,
                      bool is_dblclick, bool ctrl, bool shift, bool alt, void *ud) {
    (void)win; (void)is_dblclick; (void)ctrl; (void)shift; (void)alt;
    UiApp *ui = ud;
    if (!pressed) return;

    /* Side mouse buttons for history */
    if (button == BTN_SIDE)  { nav_back(ui); return; }
    if (button == BTN_EXTRA) { nav_forward(ui); return; }

    int hi = hit_find(ui, x, y);

    /* Right click opens context menu on any game poster/row */
    if (button == BTN_RIGHT) {
        ui->picker = PICKER_NONE;
        ui->settings_open = false;
        if (hi >= 0 && (ui->hits[hi].kind == HIT_GAME_OPEN || ui->hits[hi].kind == HIT_GAME_PLAY)) {
            ui->ctx_open = true;
            ui->ctx_x = x;
            ui->ctx_y = y;
            ui->ctx_appid = ui->hits[hi].u32;
            request_redraw(ui);
            return;
        }
        if (ui->ctx_open) { ui->ctx_open = false; request_redraw(ui); }
        return;
    }

    if (button != BTN_LEFT) return;

    /* Clicking outside picker closes it first */
    if (ui->picker != PICKER_NONE && (hi < 0 || ui->hits[hi].kind != HIT_PICKER_OPTION)) {
        ui->picker = PICKER_NONE;
        request_redraw(ui);
        return;
    }
    /* Clicking outside context menu closes it */
    if (ui->ctx_open && (hi < 0 || (ui->hits[hi].kind < HIT_CTX_PLAY || ui->hits[hi].kind > HIT_CTX_BODY))) {
        ui->ctx_open = false;
        request_redraw(ui);
        return;
    }
    /* Clicking outside settings popover closes it */
    if (ui->settings_open &&
        (hi < 0 || (ui->hits[hi].kind != HIT_SETTINGS_BTN &&
                    (ui->hits[hi].kind < HIT_SET_AUTO_CLOSE || ui->hits[hi].kind > HIT_SET_POPOVER_BODY)))) {
        ui->settings_open = false;
        request_redraw(ui);
        return;
    }
    /* Clicking outside modal closes it */
    if (ui->modal != MODAL_NONE && (hi < 0 || !hit_inside_modal(ui, ui->hits[hi].kind))) {
        if (ui->modal == MODAL_STEAM_QR) store_qr_cancel(ui->sc);
        if (ui->modal == MODAL_GAME_PROPS) commit_detail_args(ui);
        ui->modal = MODAL_NONE;
        ui->focus = FOCUS_NONE;
        ui->uninstall_armed = false;
        request_redraw(ui);
        return;
    }

    /* Blur text fields when clicking elsewhere */
    if (ui->focus == FOCUS_DETAIL_ARGS && (hi < 0 || ui->hits[hi].kind != HIT_DETAIL_ARGS_BOX)) {
        commit_detail_args(ui);
        ui->focus = FOCUS_NONE;
    } else if (ui->focus == FOCUS_FILTER && (hi < 0 || ui->hits[hi].kind != HIT_FILTER_BOX)) {
        ui->focus = FOCUS_NONE;
    } else if (ui->focus == FOCUS_STORE_SEARCH && (hi < 0 || ui->hits[hi].kind != HIT_STORE_SEARCH_BOX)) {
        ui->focus = FOCUS_NONE;
    }

    if (hi < 0) { request_redraw(ui); return; }
    HitRect h = ui->hits[hi];

    switch (h.kind) {
    case HIT_BACK:    nav_back(ui); break;
    case HIT_FORWARD: nav_forward(ui); break;
    case HIT_BREADCRUMB_PARENT:
        if (ui->cur.kind == VIEW_DETAIL) {
            Game *g = steam_find_game(ui->st, ui->cur.appid);
            NavTarget nt = { .kind = (g && g->is_nonsteam) ? VIEW_NONSTEAM
                                     : ((g && g->is_installed) ? VIEW_INSTALLED : VIEW_ALL) };
            navigate_to(ui, nt, true);
        } else if (ui->cur.kind == VIEW_STORE) {
            ui->store_q = (StoreQuery){ .tab = STORE_TAB_DISCOVER, .tagid = 0, .sort = STORE_SORT_TOP_SELLERS, .price = STORE_PRICE_ANY };
            te_clear(&ui->te_store_search);
            ui->main_scroll = 0.0;
            trigger_store_view_fetch(ui, false);
            request_redraw(ui);
        } else if (ui->cur.kind == VIEW_STORE_DETAIL) {
            navigate_to(ui, (NavTarget){ .kind = VIEW_STORE }, true);
        } else {
            navigate_to(ui, (NavTarget){ .kind = VIEW_ALL }, true);
        }
        break;
    case HIT_STATUS_PILL:
        if (ui->st->running_appid != 0)
            navigate_to(ui, (NavTarget){ .kind = VIEW_DETAIL, .appid = ui->st->running_appid }, true);
        else
            navigate_to(ui, (NavTarget){ .kind = VIEW_DOWNLOADS }, true);
        break;
    case HIT_FILTER_BOX:
        ui->focus = FOCUS_FILTER;
        request_redraw(ui);
        break;
    case HIT_FILTER_CLEAR:
        te_clear(&ui->te_filter);
        ui->list_dirty = true;
        ui->focus = FOCUS_NONE;
        request_redraw(ui);
        break;
    case HIT_REFRESH:
        if (ui->cur.kind == VIEW_STORE) {
            trigger_store_view_fetch(ui, true);
            ui_toast(ui, "Refreshing Steam Store...");
        } else if (ui->cur.kind == VIEW_WISHLIST) {
            store_req_wishlist(ui->sc, true);
            ui_toast(ui, "Refreshing Steam Wishlist...");
        } else if (ui->cur.kind == VIEW_STORE_DETAIL && ui->cur.appid != 0) {
            store_req_detail(ui->sc, ui->cur.appid);
            ui_toast(ui, "Refreshing Store details...");
        } else {
            steam_reload(ui->st);
            ui->detail_loaded_appid = 0;
            ui->list_dirty = true;
            if (ui->tray) tray_sync(ui->tray, ui->st);
            ui_toast(ui, "Library refreshed from disk");
        }
        request_redraw(ui);
        break;
    case HIT_SETTINGS_BTN:
        ui->settings_open = !ui->settings_open;
        ui->picker = PICKER_NONE;
        request_redraw(ui);
        break;

    case HIT_NAV_INSTALLED: navigate_to(ui, (NavTarget){ .kind = VIEW_INSTALLED }, true); break;
    case HIT_NAV_RECENT:    navigate_to(ui, (NavTarget){ .kind = VIEW_RECENT }, true); break;
    case HIT_NAV_ALL:       navigate_to(ui, (NavTarget){ .kind = VIEW_ALL }, true); break;
    case HIT_NAV_DOWNLOADS: navigate_to(ui, (NavTarget){ .kind = VIEW_DOWNLOADS }, true); break;
    case HIT_NAV_NONSTEAM:  navigate_to(ui, (NavTarget){ .kind = VIEW_NONSTEAM }, true); break;
    case HIT_NAV_STORE:     navigate_to(ui, (NavTarget){ .kind = VIEW_STORE }, true); break;
    case HIT_NAV_WISHLIST:  navigate_to(ui, (NavTarget){ .kind = VIEW_WISHLIST }, true); break;
    case HIT_NAV_FAVORITES: navigate_to(ui, (NavTarget){ .kind = VIEW_FAVORITES }, true); break;
    case HIT_NAV_COLLECTION:
        navigate_to(ui, (NavTarget){ .kind = VIEW_COLLECTION, .col_idx = (size_t)h.idx }, true);
        break;
    case HIT_NAV_PROFILE:   navigate_to(ui, (NavTarget){ .kind = VIEW_PROFILE }, true); break;
    case HIT_NAV_ADD_NONSTEAM: open_nonsteam_modal(ui, NULL); break;
    case HIT_NAV_NEW_COL:
        ui->modal = MODAL_NEW_COLLECTION;
        te_clear(&ui->te_col_name);
        ui->focus = FOCUS_COL_NAME;
        request_redraw(ui);
        break;

    case HIT_STORE_TAB:
        ui->store_q.tab = (StoreTab)h.u32;
        ui->store_q.tagid = 0;
        ui->store_q.sort = STORE_SORT_TOP_SELLERS;
        ui->store_q.price = STORE_PRICE_ANY;
        ui->main_scroll = 0.0;
        trigger_store_view_fetch(ui, false);
        request_redraw(ui);
        break;
    case HIT_STORE_CAT:
    case HIT_STORE_DETAIL_GENRE:
        open_store_genre(ui, h.u32);
        break;
    case HIT_STORE_FEAT_PREV: {
        int tp = ui->store_feat_pages > 0 ? ui->store_feat_pages : 1;
        ui->store_feat_page = (ui->store_feat_page + tp - 1) % tp;
        request_redraw(ui);
        break;
    }
    case HIT_STORE_FEAT_NEXT: {
        int tp = ui->store_feat_pages > 0 ? ui->store_feat_pages : 1;
        ui->store_feat_page = (ui->store_feat_page + 1) % tp;
        request_redraw(ui);
        break;
    }
    case HIT_STORE_SHELF_ALL:
        ui->store_q.tagid = 0;
        ui->store_q.sort = STORE_SORT_TOP_SELLERS;
        ui->store_q.price = STORE_PRICE_ANY;
        if (h.u32 == 0) ui->store_q.tab = STORE_TAB_SPECIALS;
        else if (h.u32 == 1) ui->store_q.tab = STORE_TAB_TOP_SELLERS;
        else if (h.u32 == 2) { ui->store_q.tab = STORE_TAB_BROWSE; ui->store_q.price = STORE_PRICE_UNDER_50; ui->store_q.sort = STORE_SORT_POPULAR; }
        else ui->store_q.tab = STORE_TAB_NEW;
        ui->main_scroll = 0.0;
        trigger_store_view_fetch(ui, false);
        request_redraw(ui);
        break;
    case HIT_STORE_GENRE_PICKER:
        ui->picker = PICKER_STORE_GENRE;
        ui->picker_x = h.x; ui->picker_y = h.y + h.h + 4.0; ui->picker_w = 164.0;
        request_redraw(ui);
        break;
    case HIT_STORE_SORT_PICKER:
        ui->picker = PICKER_STORE_SORT;
        ui->picker_x = h.x; ui->picker_y = h.y + h.h + 4.0; ui->picker_w = 152.0;
        request_redraw(ui);
        break;
    case HIT_STORE_PRICE_PICKER:
        ui->picker = PICKER_STORE_PRICE;
        ui->picker_x = h.x; ui->picker_y = h.y + h.h + 4.0; ui->picker_w = 148.0;
        request_redraw(ui);
        break;
    case HIT_STORE_HIDE_OWNED:
        if (ui->store_q.tab == STORE_TAB_SEARCH) ui->store_search_hide_owned = !ui->store_search_hide_owned;
        else ui->store_hide_owned = !ui->store_hide_owned;
        request_redraw(ui);
        break;
    case HIT_STORE_SEARCH_BOX:
        ui->focus = FOCUS_STORE_SEARCH;
        request_redraw(ui);
        break;
    case HIT_STORE_SEARCH_CLEAR:
        te_clear(&ui->te_store_search);
        ui->focus = FOCUS_NONE;
        if (ui->store_q.tab == STORE_TAB_SEARCH) {
            ui->store_q.tab = STORE_TAB_DISCOVER;
            trigger_store_view_fetch(ui, false);
        }
        request_redraw(ui);
        break;
    case HIT_STORE_OPEN:
        navigate_to(ui, (NavTarget){ .kind = VIEW_STORE_DETAIL, .appid = h.u32 }, true);
        break;
    case HIT_STORE_BUY_HELIUM: {
        char url[96];
        snprintf(url, sizeof(url), "https://store.steampowered.com/app/%u/", h.u32);
        steam_open_url_browser(url);
        ui_toast(ui, "Opening Store page in Helium...");
        break;
    }
    case HIT_STORE_OPEN_STEAM: {
        char uri[64];
        snprintf(uri, sizeof(uri), "steam://store/%u", h.u32);
        steam_uri_action(ui->st, uri, false);
        ui_toast(ui, "Opening in Steam client...");
        break;
    }
    case HIT_STORE_OPEN_LIB:
        navigate_to(ui, (NavTarget){ .kind = VIEW_DETAIL, .appid = h.u32 }, true);
        break;
    case HIT_STORE_TOGGLE_WL:
        if (store_is_signed_in(ui->sc)) {
            bool currently_wl = store_is_wishlisted(ui->sc, h.u32);
            store_req_wishlist_toggle(ui->sc, h.u32, !currently_wl);
            ui_toast(ui, currently_wl ? "Removing from Wishlist..." : "Adding to Wishlist...");
        } else {
            store_set_pending_wishlist_appid(ui->sc, h.u32);
            ui->settings_open = false;
            ui->picker = PICKER_NONE;
            ui->modal = MODAL_STEAM_QR;
            ui->last_qr_poll = mono_sec();
            store_qr_begin(ui->sc);
            request_redraw(ui);
        }
        break;
    case HIT_STORE_SHOT:
        ui->preview_shot_idx = h.idx;
        ui->modal = MODAL_SHOT_PREVIEW;
        request_redraw(ui);
        break;
    case HIT_SHOT_PREV: {
        const StoreDetail *sd = store_get_detail(ui->sc);
        if (sd && sd->shot_count > 1) {
            ui->preview_shot_idx = (ui->preview_shot_idx + sd->shot_count - 1) % sd->shot_count;
            request_redraw(ui);
        }
        break;
    }
    case HIT_SHOT_NEXT: {
        const StoreDetail *sd = store_get_detail(ui->sc);
        if (sd && sd->shot_count > 1) {
            ui->preview_shot_idx = (ui->preview_shot_idx + 1) % sd->shot_count;
            request_redraw(ui);
        }
        break;
    }
    case HIT_WL_SORT_TRIGGER:
        ui->picker = PICKER_WL_SORT;
        ui->picker_x = h.x; ui->picker_y = h.y + h.h + 4.0; ui->picker_w = 148.0;
        request_redraw(ui);
        break;
    case HIT_WL_AUTH_BTN:
    case HIT_SET_STEAM_AUTH:
        ui->settings_open = false;
        ui->picker = PICKER_NONE;
        if (store_is_signed_in(ui->sc)) {
            store_sign_out(ui->sc);
            ui_toast(ui, "Signed out of Steam Web Auth");
        } else {
            store_set_pending_wishlist_appid(ui->sc, 0);
            ui->modal = MODAL_STEAM_QR;
            ui->last_qr_poll = mono_sec();
            store_qr_begin(ui->sc);
            request_redraw(ui);
        }
        break;

    case HIT_SORT_TRIGGER:
        ui->picker = PICKER_SORT;
        ui->picker_x = h.x; ui->picker_y = h.y + h.h + 4.0; ui->picker_w = 148.0;
        request_redraw(ui);
        break;
    case HIT_VIEW_GRID:
        if (ui->st->config.list_view) {
            ui->st->config.list_view = false;
            steam_save_config(ui->st);
            request_redraw(ui);
        }
        break;
    case HIT_VIEW_LIST:
        if (!ui->st->config.list_view) {
            ui->st->config.list_view = true;
            steam_save_config(ui->st);
            request_redraw(ui);
        }
        break;

    case HIT_GAME_OPEN:
        navigate_to(ui, (NavTarget){ .kind = VIEW_DETAIL, .appid = h.u32 }, true);
        break;
    case HIT_GAME_PLAY:
    case HIT_DETAIL_PRIMARY:
        ui_launch_appid(ui, h.u32);
        break;
    case HIT_GAME_FAV:
    case HIT_DETAIL_FAV: {
        Game *g = steam_find_game(ui->st, h.u32);
        if (g) {
            steam_toggle_favorite(ui->st, g);
            if (ui->cur.kind == VIEW_FAVORITES) ui->list_dirty = true;
            request_redraw(ui);
        }
        break;
    }

    case HIT_DETAIL_PROPS: {
        Game *g = steam_find_game(ui->st, h.u32);
        if (!g) break;
        if (g->is_nonsteam && !g->from_steam_shortcuts) {
            open_nonsteam_modal(ui, g);
        } else {
            ui->settings_open = false;
            ui->picker = PICKER_NONE;
            ui->ctx_open = false;
            ui->uninstall_armed = false;
            ui->modal = (ui->modal == MODAL_GAME_PROPS) ? MODAL_NONE : MODAL_GAME_PROPS;
            request_redraw(ui);
        }
        break;
    }
    case HIT_DETAIL_COL_LINK:
        navigate_to(ui, (NavTarget){ .kind = VIEW_COLLECTION, .col_idx = (size_t)h.idx }, true);
        break;
    case HIT_DETAIL_ACH_TAB:
        ui->ach_filter = (int)h.u32;
        request_redraw(ui);
        break;
    case HIT_PROPS_COL_EDIT:
        ui->picker = PICKER_GAME_COLLECTIONS;
        ui->picker_x = h.x - 120.0; ui->picker_y = h.y + h.h + 4.0; ui->picker_w = 178.0;
        request_redraw(ui);
        break;
    case HIT_DETAIL_OPEN_DIR: {
        Game *g = steam_find_game(ui->st, h.u32);
        if (g && g->install_dir[0]) steam_open_in_wlfm(g->install_dir);
        break;
    }
    case HIT_DETAIL_OPEN_PFX:
        if (ui->detail.compatdata_path[0]) steam_open_in_wlfm(ui->detail.compatdata_path);
        break;
    case HIT_DETAIL_VERIFY: {
        char uri[64];
        snprintf(uri, sizeof(uri), "steam://validate/%u", h.u32);
        steam_uri_action(ui->st, uri, true);
        ui_toast(ui, "Verifying local files via Steam...");
        break;
    }
    case HIT_DETAIL_EDIT_NS: {
        Game *g = steam_find_game(ui->st, h.u32);
        if (g) open_nonsteam_modal(ui, g);
        break;
    }
    case HIT_DETAIL_STORE:
        navigate_to(ui, (NavTarget){ .kind = VIEW_STORE_DETAIL, .appid = h.u32 }, true);
        break;
    case HIT_DETAIL_UNINSTALL: {
        Game *g = steam_find_game(ui->st, h.u32);
        if (!g) break;
        if (!ui->uninstall_armed) {
            ui->uninstall_armed = true;
            request_redraw(ui);
        } else {
            ui->uninstall_armed = false;
            if (g->is_nonsteam) {
                steam_remove_nonsteam(ui->st, g->appid);
                ui_toast(ui, "Removed Non-Steam game");
                navigate_to(ui, (NavTarget){ .kind = VIEW_NONSTEAM }, true);
            } else {
                char uri[64];
                snprintf(uri, sizeof(uri), "steam://uninstall/%u", g->appid);
                steam_uri_action(ui->st, uri, true);
                ui_toast(ui, "Uninstalling via Steam...");
            }
        }
        break;
    }
    case HIT_DETAIL_MODE_PICKER:
        ui->picker = PICKER_LAUNCH_MODE;
        ui->picker_x = h.x; ui->picker_y = h.y + h.h + 4.0; ui->picker_w = h.w;
        request_redraw(ui);
        break;
    case HIT_DETAIL_PROTON_PICKER:
        ui->picker = PICKER_DETAIL_PROTON;
        ui->picker_x = h.x; ui->picker_y = h.y + h.h + 4.0; ui->picker_w = h.w;
        request_redraw(ui);
        break;
    case HIT_DETAIL_TOGGLE_GM:
    case HIT_DETAIL_TOGGLE_MH:
    case HIT_DETAIL_TOGGLE_GS:
    case HIT_DETAIL_TOGGLE_AC: {
        Game *g = steam_find_game(ui->st, h.u32);
        if (!g) break;
        if (h.kind == HIT_DETAIL_TOGGLE_GM) g->use_gamemode = !g->use_gamemode;
        else if (h.kind == HIT_DETAIL_TOGGLE_MH) g->use_mangohud = !g->use_mangohud;
        else if (h.kind == HIT_DETAIL_TOGGLE_GS) g->use_gamescope = !g->use_gamescope;
        else if (h.kind == HIT_DETAIL_TOGGLE_AC) g->auto_close_steam = !g->auto_close_steam;
        g->has_override = true;
        if (g->is_nonsteam && !g->from_steam_shortcuts) {
            steam_add_or_update_nonsteam(ui->st, g->appid, g->name, g->nonsteam_exe,
                                         g->nonsteam_workdir, g->proton_name, g->launch_args,
                                         g->use_gamemode, g->use_mangohud, g->use_gamescope, NULL);
        } else {
            steam_save_config(ui->st);
        }
        request_redraw(ui);
        break;
    }
    case HIT_DETAIL_ARGS_BOX:
        ui->focus = FOCUS_DETAIL_ARGS;
        request_redraw(ui);
        break;
    case HIT_DETAIL_CLEAR_SHADER: {
        Game *g = steam_find_game(ui->st, h.u32);
        uint64_t freed = 0;
        if (g && steam_clear_shadercache(ui->st, g, &freed)) {
            ui->detail.shadercache_bytes = 0;
            char sz[32], msg[96];
            fmt_bytes(freed, sz, sizeof(sz));
            snprintf(msg, sizeof(msg), "Cleared %s shader cache", sz);
            ui_toast(ui, msg);
        }
        break;
    }

    case HIT_DL_SHUTDOWN_STEAM:
    case HIT_SET_SHUTDOWN_STEAM:
        steam_shutdown();
        ui->settings_open = false;
        ui_toast(ui, "Shutting down Steam...");
        break;
    case HIT_DL_OPEN_STEAM:
        steam_uri_action(ui->st, "steam://open/downloads", false);
        ui_toast(ui, "Opening Steam Downloads...");
        break;
    case HIT_DL_UPDATE_GAME: {
        char uri[64];
        snprintf(uri, sizeof(uri), "steam://validate/%u", h.u32);
        steam_uri_action(ui->st, uri, true);
        ui_toast(ui, "Starting update via Steam...");
        break;
    }

    case HIT_SET_AUTO_CLOSE:
        ui->st->config.auto_close_steam = !ui->st->config.auto_close_steam;
        steam_save_config(ui->st);
        request_redraw(ui);
        break;
    case HIT_SET_DEF_GM:
        ui->st->config.default_gamemode = !ui->st->config.default_gamemode;
        steam_save_config(ui->st);
        request_redraw(ui);
        break;
    case HIT_SET_DEF_MH:
        ui->st->config.default_mangohud = !ui->st->config.default_mangohud;
        steam_save_config(ui->st);
        request_redraw(ui);
        break;
    case HIT_SET_KEEP_TRAY:
        ui->st->config.keep_in_tray = !ui->st->config.keep_in_tray;
        steam_save_config(ui->st);
        request_redraw(ui);
        break;
    case HIT_SET_DEF_PROTON:
        ui->picker = PICKER_SETTINGS_PROTON;
        ui->picker_x = h.x; ui->picker_y = h.y + h.h + 4.0; ui->picker_w = h.w;
        request_redraw(ui);
        break;
    case HIT_SET_LOW_BLOAT: {
        char msg[192] = {0};
        steam_apply_low_bloat(ui->st, msg, sizeof(msg));
        ui_toast(ui, msg);
        break;
    }
    case HIT_SET_OPEN_STORE:
        steam_uri_action(ui->st, "steam://open/main", false);
        ui->settings_open = false;
        ui_toast(ui, "Opening Steam Store...");
        break;

    case HIT_PICKER_OPTION:
        apply_picker_choice(ui, (PickerKind)h.u32, h.idx);
        break;

    case HIT_CTX_PLAY:   ui->ctx_open = false; ui_launch_appid(ui, h.u32); break;
    case HIT_CTX_DETAIL: ui->ctx_open = false; navigate_to(ui, (NavTarget){ .kind = VIEW_DETAIL, .appid = h.u32 }, true); break;
    case HIT_CTX_FAV: {
        ui->ctx_open = false;
        Game *g = steam_find_game(ui->st, h.u32);
        if (g) { steam_toggle_favorite(ui->st, g); ui->list_dirty = true; request_redraw(ui); }
        break;
    }
    case HIT_CTX_FOLDER: {
        ui->ctx_open = false;
        Game *g = steam_find_game(ui->st, h.u32);
        if (g && g->install_dir[0]) steam_open_in_wlfm(g->install_dir);
        break;
    }
    case HIT_CTX_EDIT_NS: {
        ui->ctx_open = false;
        Game *g = steam_find_game(ui->st, h.u32);
        if (g) open_nonsteam_modal(ui, g);
        break;
    }

    case HIT_MODAL_FIELD:
        ui->focus = (FocusField)h.u32;
        request_redraw(ui);
        break;
    case HIT_MODAL_PROTON_PICKER:
        ui->picker = PICKER_MODAL_PROTON;
        ui->picker_x = h.x; ui->picker_y = h.y + h.h + 4.0; ui->picker_w = h.w;
        request_redraw(ui);
        break;
    case HIT_MODAL_TOGGLE_GM: ui->modal_gm = !ui->modal_gm; request_redraw(ui); break;
    case HIT_MODAL_TOGGLE_MH: ui->modal_mh = !ui->modal_mh; request_redraw(ui); break;
    case HIT_MODAL_TOGGLE_GS: ui->modal_gs = !ui->modal_gs; request_redraw(ui); break;
    case HIT_MODAL_CANCEL:
        if (ui->modal == MODAL_STEAM_QR) store_qr_cancel(ui->sc);
        if (ui->modal == MODAL_GAME_PROPS) commit_detail_args(ui);
        ui->modal = MODAL_NONE;
        ui->focus = FOCUS_NONE;
        ui->uninstall_armed = false;
        request_redraw(ui);
        break;
    case HIT_MODAL_SAVE:
        if (ui->modal == MODAL_NEW_COLLECTION) {
            if (ui->te_col_name.len > 0) {
                steam_create_collection(ui->st, ui->te_col_name.buf);
                ui->modal = MODAL_NONE;
                ui->focus = FOCUS_NONE;
                ui_toast(ui, "Collection created");
            }
        } else if (ui->modal == MODAL_NONSTEAM) {
            if (ui->te_ns_name.len == 0 || ui->te_ns_exe.len == 0) {
                ui_toast(ui, "Name and Executable Path are required");
            } else {
                uint32_t nid = 0;
                if (steam_add_or_update_nonsteam(ui->st, ui->modal_edit_appid,
                                                 ui->te_ns_name.buf, ui->te_ns_exe.buf,
                                                 ui->te_ns_wd.buf, ui->modal_proton,
                                                 ui->te_ns_args.buf, ui->modal_gm, ui->modal_mh,
                                                 ui->modal_gs, &nid)) {
                    ui->modal = MODAL_NONE;
                    ui->focus = FOCUS_NONE;
                    ui->list_dirty = true;
                    ui->detail_loaded_appid = 0;
                    if (ui->tray) tray_sync(ui->tray, ui->st);
                    ui_toast(ui, ui->modal_edit_appid ? "Non-Steam game updated" : "Non-Steam game added");
                    navigate_to(ui, (NavTarget){ .kind = VIEW_DETAIL, .appid = nid }, true);
                }
            }
        }
        break;

    default: break;
    }
}

static TextEdit *focused_te(UiApp *ui) {
    switch (ui->focus) {
    case FOCUS_FILTER:       return &ui->te_filter;
    case FOCUS_STORE_SEARCH: return &ui->te_store_search;
    case FOCUS_DETAIL_ARGS:  return &ui->te_detail_args;
    case FOCUS_NS_NAME:      return &ui->te_ns_name;
    case FOCUS_NS_EXE:       return &ui->te_ns_exe;
    case FOCUS_NS_WD:        return &ui->te_ns_wd;
    case FOCUS_NS_ARGS:      return &ui->te_ns_args;
    case FOCUS_COL_NAME:     return &ui->te_col_name;
    default: return NULL;
    }
}

static void cb_key(WlWin *win, xkb_keysym_t sym, const char *utf8,
                   bool ctrl, bool shift, bool alt, void *ud) {
    UiApp *ui = ud;

    if (sym == XKB_KEY_Escape) {
        if (ui->picker != PICKER_NONE) { ui->picker = PICKER_NONE; request_redraw(ui); return; }
        if (ui->ctx_open) { ui->ctx_open = false; request_redraw(ui); return; }
        if (ui->modal != MODAL_NONE) {
            if (ui->modal == MODAL_STEAM_QR) store_qr_cancel(ui->sc);
            if (ui->modal == MODAL_GAME_PROPS) commit_detail_args(ui);
            ui->modal = MODAL_NONE;
            ui->focus = FOCUS_NONE;
            ui->uninstall_armed = false;
            request_redraw(ui);
            return;
        }
        if (ui->settings_open) { ui->settings_open = false; request_redraw(ui); return; }
        if (ui->focus == FOCUS_FILTER) {
            te_clear(&ui->te_filter);
            ui->focus = FOCUS_NONE;
            ui->list_dirty = true;
            request_redraw(ui);
            return;
        }
        if (ui->focus == FOCUS_STORE_SEARCH) {
            ui->focus = FOCUS_NONE;
            request_redraw(ui);
            return;
        }
        if (ui->focus == FOCUS_DETAIL_ARGS) {
            commit_detail_args(ui);
            ui->focus = FOCUS_NONE;
            request_redraw(ui);
            return;
        }
        if (ui->cur.kind == VIEW_DETAIL || ui->cur.kind == VIEW_STORE_DETAIL) { nav_back(ui); return; }
        return;
    }

    if (ui->modal == MODAL_SHOT_PREVIEW) {
        const StoreDetail *sd = store_get_detail(ui->sc);
        if (sd && sd->shot_count > 1) {
            if (sym == XKB_KEY_Left) {
                ui->preview_shot_idx = (ui->preview_shot_idx + sd->shot_count - 1) % sd->shot_count;
                request_redraw(ui);
                return;
            }
            if (sym == XKB_KEY_Right) {
                ui->preview_shot_idx = (ui->preview_shot_idx + 1) % sd->shot_count;
                request_redraw(ui);
                return;
            }
        }
        return;
    }

    if (ctrl && (sym == XKB_KEY_q || sym == XKB_KEY_Q)) {
        wl_win_close(win);
        return;
    }

    if (ui->modal == MODAL_NONSTEAM && sym == XKB_KEY_Tab) {
        if (ui->focus == FOCUS_NS_NAME) ui->focus = FOCUS_NS_EXE;
        else if (ui->focus == FOCUS_NS_EXE) ui->focus = FOCUS_NS_WD;
        else if (ui->focus == FOCUS_NS_WD) ui->focus = FOCUS_NS_ARGS;
        else ui->focus = FOCUS_NS_NAME;
        request_redraw(ui);
        return;
    }

    TextEdit *te = focused_te(ui);
    if (te) {
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            if (ui->focus == FOCUS_DETAIL_ARGS) {
                commit_detail_args(ui);
                ui->focus = FOCUS_NONE;
                ui_toast(ui, "Launch arguments saved");
                return;
            }
            if (ui->focus == FOCUS_FILTER) {
                ui->focus = FOCUS_NONE;
                request_redraw(ui);
                return;
            }
            if (ui->focus == FOCUS_STORE_SEARCH) {
                if (ui->te_store_search.len > 0) {
                    ui->store_q.tab = STORE_TAB_SEARCH;
                    ui->main_scroll = 0.0;
                    store_req_search(ui->sc, ui->te_store_search.buf);
                }
                ui->focus = FOCUS_NONE;
                request_redraw(ui);
                return;
            }
            if (ui->modal == MODAL_NEW_COLLECTION && ui->te_col_name.len > 0) {
                steam_create_collection(ui->st, ui->te_col_name.buf);
                ui->modal = MODAL_NONE;
                ui->focus = FOCUS_NONE;
                ui_toast(ui, "Collection created");
                return;
            }
        }
        if (te_handle_key(te, win, sym, utf8, ctrl, shift, alt)) {
            if (ui->focus == FOCUS_FILTER) {
                ui->list_dirty = true;
                ui->main_scroll = 0.0;
            }
            request_redraw(ui);
        }
        return;
    }

    /* Global shortcuts when no text field is focused */
    if ((ctrl && (sym == XKB_KEY_f || sym == XKB_KEY_F)) || (!ctrl && !alt && sym == XKB_KEY_slash)) {
        ui->focus = (ui->cur.kind == VIEW_STORE) ? FOCUS_STORE_SEARCH : FOCUS_FILTER;
        request_redraw(ui);
        return;
    }
    if (alt && (sym == XKB_KEY_i || sym == XKB_KEY_I) && ui->cur.kind == VIEW_DETAIL) {
        Game *g = steam_find_game(ui->st, ui->cur.appid);
        if (g) {
            if (g->is_nonsteam && !g->from_steam_shortcuts) open_nonsteam_modal(ui, g);
            else {
                ui->modal = (ui->modal == MODAL_GAME_PROPS) ? MODAL_NONE : MODAL_GAME_PROPS;
                ui->uninstall_armed = false;
                request_redraw(ui);
            }
        }
        return;
    }
    if (alt && sym == XKB_KEY_Left)  { nav_back(ui); return; }
    if (alt && sym == XKB_KEY_Right) { nav_forward(ui); return; }
    if (sym == XKB_KEY_F5 || (ctrl && (sym == XKB_KEY_r || sym == XKB_KEY_R))) {
        if (ui->cur.kind == VIEW_STORE) {
            trigger_store_view_fetch(ui, true);
            ui_toast(ui, "Refreshing Steam Store...");
        } else if (ui->cur.kind == VIEW_WISHLIST) {
            store_req_wishlist(ui->sc, true);
            ui_toast(ui, "Refreshing Steam Wishlist...");
        } else if (ui->cur.kind == VIEW_STORE_DETAIL && ui->cur.appid != 0) {
            store_req_detail(ui->sc, ui->cur.appid);
            ui_toast(ui, "Refreshing Store details...");
        } else {
            steam_reload(ui->st);
            ui->detail_loaded_appid = 0;
            ui->list_dirty = true;
            if (ui->tray) tray_sync(ui->tray, ui->st);
            ui_toast(ui, "Library refreshed");
        }
        request_redraw(ui);
        return;
    }
    if (sym == XKB_KEY_Page_Down) { ui->main_scroll += 320.0; request_redraw(ui); }
    else if (sym == XKB_KEY_Page_Up) { ui->main_scroll -= 320.0; request_redraw(ui); }
}

static bool cb_close(WlWin *win, void *ud) {
    (void)win;
    UiApp *ui = ud;
    commit_detail_args(ui);
    return true;
}

static const WlWinCallbacks g_cbs = {
    .on_draw = cb_draw,
    .on_frame = NULL,
    .on_resize = cb_resize,
    .on_button = cb_button,
    .on_motion = cb_motion,
    .on_leave = cb_leave,
    .on_scroll = cb_scroll,
    .on_key = cb_key,
    .on_close = cb_close,
};

const WlWinCallbacks *ui_get_callbacks(void) { return &g_cbs; }

/* ---------- Lifecycle & Timers ---------- */

UiApp *ui_create(SteamState *st, StoreClient *sc, Renderer *r, CoverCache *cc) {
    UiApp *ui = calloc(1, sizeof(*ui));
    if (!ui) return NULL;
    ui->st = st;
    ui->sc = sc;
    ui->r = r;
    ui->cc = cc;
    ui->hov_kind = HIT_NONE;
    ui->cur = (NavTarget){ .kind = VIEW_INSTALLED };
    ui->hist[0] = ui->cur;
    ui->hist_len = 1;
    ui->hist_pos = 0;
    ui->list_dirty = true;
    ui->store_q = (StoreQuery){ .tab = STORE_TAB_DISCOVER, .tagid = 0, .sort = STORE_SORT_TOP_SELLERS, .price = STORE_PRICE_ANY };
    ui->store_hide_owned = true;
    ui->store_search_hide_owned = false;
    return ui;
}

void ui_destroy(UiApp *ui) {
    if (!ui) return;
    steam_detail_free(&ui->detail);
    free(ui->filtered);
    free(ui);
}

void ui_attach_window(UiApp *ui, WlWin *win, Tray *tray) {
    if (!ui) return;
    ui->win = win;
    ui->tray = tray;
}

void ui_on_live_update(UiApp *ui) {
    if (!ui) return;
    ui->list_dirty = true;
    request_redraw(ui);
}

void ui_on_store_update(UiApp *ui, const char *toast_msg) {
    if (!ui) return;
    if (ui->sc && store_qr_just_succeeded(ui->sc)) {
        if (ui->modal == MODAL_STEAM_QR) {
            ui->modal = MODAL_NONE;
            ui->focus = FOCUS_NONE;
        }
        uint32_t pend = store_pending_wishlist_appid(ui->sc);
        if (pend != 0) {
            store_set_pending_wishlist_appid(ui->sc, 0);
            store_req_wishlist_toggle(ui->sc, pend, !store_is_wishlisted(ui->sc, pend));
        }
    }
    if (toast_msg && *toast_msg) ui_toast(ui, toast_msg);
    request_redraw(ui);
}

bool ui_should_quit(const UiApp *ui) { return ui && ui->quit_req; }
void ui_request_quit(UiApp *ui) { if (ui) ui->quit_req = true; }

int ui_next_timeout_ms(const UiApp *ui) {
    if (!ui) return -1;
    int t = -1;
    double now = mono_sec();
    if (ui->toast_msg[0] && ui->toast_until > now) {
        int ms = (int)ceil((ui->toast_until - now) * 1000.0) + 10;
        if (ms < 50) ms = 50;
        t = ms;
    }
    if (ui->st->active_downloads > 0) {
        if (t < 0 || t > 1000) t = 1000;
    }
    if (ui->modal == MODAL_STEAM_QR && ui->sc && store_qr_is_active(ui->sc)) {
        if (t < 0 || t > 2500) t = 2500;
    }
    return t;
}

bool ui_tick_timers(UiApp *ui) {
    if (!ui) return false;
    bool changed = false;
    double now = mono_sec();
    if (ui->toast_msg[0] && now >= ui->toast_until) {
        ui->toast_msg[0] = '\0';
        ui->toast_until = 0.0;
        request_redraw(ui);
    }
    if (ui->st->active_downloads > 0 && now - ui->last_dl_poll >= 0.95) {
        ui->last_dl_poll = now;
        if (steam_poll_live(ui->st)) {
            request_redraw(ui);
            changed = true;
        }
    }
    if (ui->modal == MODAL_STEAM_QR && ui->sc && store_qr_is_active(ui->sc) &&
        now - ui->last_qr_poll >= 2.4) {
        ui->last_qr_poll = now;
        store_qr_poll(ui->sc);
    }
    return changed;
}

/* ---------- Offscreen Visual Audit Renderer (--render-shot) ---------- */

bool ui_render_shot(UiApp *ui, const char *out_png, const char *view_name, int w, int h, double scale) {
    if (!ui || !out_png || !view_name) return false;
    ui->sync_covers = true;
    ui->settings_open = false;
    ui->modal = MODAL_NONE;
    ui->picker = PICKER_NONE;
    ui->ctx_open = false;

    if (strcmp(view_name, "library") == 0) {
        ui->st->config.list_view = false;
        navigate_to(ui, (NavTarget){ .kind = VIEW_ALL }, false);
    } else if (strcmp(view_name, "installed") == 0) {
        ui->st->config.list_view = false;
        navigate_to(ui, (NavTarget){ .kind = VIEW_INSTALLED }, false);
    } else if (strcmp(view_name, "list") == 0) {
        ui->st->config.list_view = true;
        navigate_to(ui, (NavTarget){ .kind = VIEW_ALL }, false);
    } else if (strcmp(view_name, "detail") == 0 || strcmp(view_name, "properties") == 0) {
        uint32_t target_id = 0;
        /* Prefer Hollow Knight (367520) or Blasphemous (774361) */
        if (steam_find_game(ui->st, 367520)) target_id = 367520;
        else if (steam_find_game(ui->st, 774361)) target_id = 774361;
        else if (ui->st->game_count > 0) target_id = ui->st->games[0].appid;
        navigate_to(ui, (NavTarget){ .kind = VIEW_DETAIL, .appid = target_id }, false);
        if (strcmp(view_name, "properties") == 0) ui->modal = MODAL_GAME_PROPS;
    } else if (strcmp(view_name, "downloads") == 0) {
        navigate_to(ui, (NavTarget){ .kind = VIEW_DOWNLOADS }, false);
    } else if (strcmp(view_name, "profile") == 0) {
        navigate_to(ui, (NavTarget){ .kind = VIEW_PROFILE }, false);
    } else if (strcmp(view_name, "settings") == 0) {
        ui->st->config.list_view = false;
        navigate_to(ui, (NavTarget){ .kind = VIEW_INSTALLED }, false);
        ui->settings_open = true;
    } else if (strcmp(view_name, "add-nonsteam") == 0) {
        ui->st->config.list_view = false;
        navigate_to(ui, (NavTarget){ .kind = VIEW_NONSTEAM }, false);
        open_nonsteam_modal(ui, NULL);
    } else if (strcmp(view_name, "store") == 0 || strcmp(view_name, "store-discover") == 0) {
        ui->store_q = (StoreQuery){ .tab = STORE_TAB_DISCOVER, .tagid = 0, .sort = STORE_SORT_TOP_SELLERS, .price = STORE_PRICE_ANY };
        ui->store_hide_owned = true;
        store_fetch_discover_sync(ui->sc);
        store_fetch_wishlist_sync(ui->sc);
        navigate_to(ui, (NavTarget){ .kind = VIEW_STORE }, false);
    } else if (strcmp(view_name, "store-browse") == 0) {
        ui->store_q = (StoreQuery){ .tab = STORE_TAB_BROWSE, .tagid = 1628, .sort = STORE_SORT_TOP_SELLERS, .price = STORE_PRICE_ANY };
        ui->store_hide_owned = false; /* show In Library dimming & Wishlist badge in audit */
        store_fetch_browse_sync(ui->sc, ui->store_q);
        store_fetch_wishlist_sync(ui->sc);
        navigate_to(ui, (NavTarget){ .kind = VIEW_STORE }, false);
    } else if (strcmp(view_name, "wishlist") == 0) {
        ui->st->config.list_view = true;
        ui->wl_sort = WL_SORT_ON_SALE;
        store_fetch_wishlist_sync(ui->sc);
        navigate_to(ui, (NavTarget){ .kind = VIEW_WISHLIST }, false);
    } else if (strcmp(view_name, "store-detail") == 0 || strcmp(view_name, "store-detail-bottom") == 0) {
        store_fetch_wishlist_sync(ui->sc);
        store_fetch_detail_sync(ui->sc, 1030300); /* Hollow Knight: Silksong */
        navigate_to(ui, (NavTarget){ .kind = VIEW_STORE_DETAIL, .appid = 1030300 }, false);
        if (strcmp(view_name, "store-detail-bottom") == 0) ui->main_scroll = 640.0;
    } else if (strcmp(view_name, "qr-auth") == 0) {
        ui->st->config.list_view = true;
        store_fetch_wishlist_sync(ui->sc);
        store_qr_begin_sync(ui->sc);
        navigate_to(ui, (NavTarget){ .kind = VIEW_WISHLIST }, false);
        ui->modal = MODAL_STEAM_QR;
    } else {
        navigate_to(ui, (NavTarget){ .kind = VIEW_INSTALLED }, false);
    }

    int pw = (int)lround((double)w * scale);
    int ph = (int)lround((double)h * scale);
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return false;
    }
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, scale, scale);
    ui_draw(ui, cr, w, h, scale);
    cairo_destroy(cr);

    cairo_status_t st = cairo_surface_write_to_png(surf, out_png);
    cairo_surface_destroy(surf);
    ui->sync_covers = false;
    return st == CAIRO_STATUS_SUCCESS;
}
