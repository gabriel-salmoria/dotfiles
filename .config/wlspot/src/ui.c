#define _GNU_SOURCE
#include "ui.h"
#include "textedit.h"
#include <ctype.h>
#include <linux/input-event-codes.h>
#include <malloc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#define TOPBAR_H      42.0
#define PLAYER_H      68.0
#define COLHDR_H      29.0
#define CTX_HDR_H    122.0
#define LYRICS_HDR_H  74.0
#define ROW_H         42.0
#define COMPACT_ROW_H 34.0
#define SIDEBAR_MIN  156.0
#define SIDEBAR_MAX  300.0
#define MAX_NAV_HIST  32
#define MAX_MENU      12

typedef enum {
    VIEW_LIKED = 0,
    VIEW_PLAYLIST,
    VIEW_ALBUMS,
    VIEW_ALBUM_DETAIL,
    VIEW_ARTISTS,
    VIEW_ARTIST_DETAIL,
    VIEW_RADIO,
    VIEW_LYRICS,
    VIEW_SEARCH,
    VIEW_QUEUE,
    VIEW_RECENT,
} ViewKind;

typedef enum {
    OV_NONE = 0,
    OV_TRACK_MENU,
    OV_PLAYLIST_MENU,
    OV_NEW_PLAYLIST,
    OV_RENAME_PLAYLIST,
    OV_SETTINGS,
} OverlayKind;

typedef enum {
    MACT_PLAY = 1,
    MACT_PLAY_NEXT,
    MACT_ADD_QUEUE,
    MACT_TOGGLE_LIKE,
    MACT_ADD_PL_SUB,
    MACT_REM_FROM_PL,
    MACT_SONG_RADIO,
    MACT_GO_ALBUM,
    MACT_GO_ARTIST,
    MACT_GO_ARTIST_SUB,
    MACT_COPY_LINK,
} MenuAct;

typedef enum {
    PMACT_PLAY = 1,
    PMACT_SHUFFLE,
    PMACT_RENAME,
    PMACT_DELETE,
    PMACT_COPY_LINK,
} PlMenuAct;

typedef enum {
    SUB_NONE = 0,
    SUB_PLAYLIST,
    SUB_ARTIST,
} SubMenuKind;

typedef struct {
    char label[64];
    char hint[16];
    MenuAct act;
    bool sep;
    bool has_sub;
    bool danger;
} CtxItem;

typedef struct {
    char label[64];
    PlMenuAct act;
    bool sep;
    bool danger;
} PlCtxItem;

typedef struct {
    ViewKind kind;
    char id[64];
    char title[192];
    char query[192];
    double scroll_y;
} NavEntry;

#define ALBUM_CACHE_CAP  8
#define ARTIST_CACHE_CAP 6
#define RADIO_CACHE_CAP  3

typedef struct {
    char id[32];
    uint64_t tick;
    Album album;
    TrackList tracks;
} AlbumCacheEntry;

typedef struct {
    char id[32];
    uint64_t tick;
    Artist artist;
    TrackList tracks;
    AlbumList albums;
    bool daemon_loaded;
} ArtistCacheEntry;

typedef struct {
    char seed_uri[96];
    uint64_t tick;
    char radio_uri[96];
    char title[192];
    char cover_url[160];
    TrackList tracks;
} RadioCacheEntry;

typedef enum {
    SORT_DEFAULT = 0,
    SORT_TITLE,
    SORT_ALBUM,
    SORT_DURATION,
} SortCol;

struct AppUi {
    Auth *auth;
    SpotDb *db;
    ApiClient *api;
    CoverCache *covers;
    DaemonIpc *ipc;
    WlWin *win;
    Renderer ren;

    PlayerState player;
    uint8_t pre_mute_vol;

    /* Cached library data */
    TrackList liked;
    AlbumList albums;
    ArtistList artists;
    PlaylistList playlists;
    TrackList recent;

    /* Active view data */
    ViewKind view;
    char view_id[64];
    char view_title[192];
    char view_cover[160];
    bool view_grid;
    TrackList view_tracks;
    Album view_album;
    Artist view_artist;
    Playlist view_playlist;
    bool view_playlist_saved;
    AlbumList artist_albums;
    bool artist_daemon_loaded;
    bool artist_fallback_tried;
    char radio_uri[96];
    bool radio_loading;

    /* In-memory view LRU caches for instant Back/Forward & Lyrics toggling */
    AlbumCacheEntry album_cache[ALBUM_CACHE_CAP];
    ArtistCacheEntry artist_cache[ARTIST_CACHE_CAP];
    RadioCacheEntry radio_cache[RADIO_CACHE_CAP];
    uint64_t cache_tick;

    /* Pending sidebar playlist play when tracks aren't cached in SQLite yet */
    char pending_pl_play_id[64];
    bool pending_pl_shuffle;

    /* Cached dynamic text hitboxes */
    double player_heart_x;
    double player_title_w;
    double player_artist_w;
    double album_artist_w;
    double queue_np_title_w;

    /* Synced lyrics state & cached Pango layout heights */
    LyricDoc lyrics;
    char lyrics_track_id[32];
    bool lyrics_loading;
    bool lyrics_fetch_pending;
    uint64_t lyrics_defer_until_ms;
    bool lyrics_user_scrolled;
    int lyrics_last_active;
    double *lyrics_line_y;
    double *lyrics_line_h;
    size_t lyrics_layout_cap;
    char lyrics_layout_tid[32];
    double lyrics_layout_col_w;
    int lyrics_layout_act;
    size_t lyrics_layout_cnt;
    bool lyrics_layout_synced;
    double lyrics_layout_pad_top;
    double lyrics_layout_content_h;
    double lyrics_col_x;
    double lyrics_col_w;
    double lyrics_hdr_title_w;

    /* Search state */
    char last_search_query[192];
    TrackList search_tracks;
    AlbumList search_albums;
    ArtistList search_artists;
    PlaylistList search_playlists;
    bool search_has_more;
    int search_offset;
    bool search_is_remote;
    bool search_debounce_pending;
    uint64_t search_edit_ms;

    /* Navigation history */
    NavEntry hist[MAX_NAV_HIST];
    int hist_count;
    int hist_pos;

    /* Sorting & local filter */
    SortCol sort_col;
    bool sort_desc;
    TextEdit filter_te;
    bool filter_focused;

    /* Layout & scrolling */
    int lw, lh;
    double scale;
    double sidebar_w;
    double sb_scroll_y;
    double scroll_y;
    double target_scroll_y;
    double max_scroll_y;
    int sel_idx;

    /* Hover & drag state */
    double mx, my;
    bool resizing_sb;
    bool dragging_seek;
    double drag_seek_frac;
    bool dragging_vol;
    bool hover_seek;
    bool hover_vol;
    bool confirm_clear_queue;

    /* Overlays */
    OverlayKind overlay;
    double menu_x, menu_y;
    CtxItem menu_items[MAX_MENU];
    int menu_count;
    int menu_hover;
    SubMenuKind menu_sub_kind;
    int menu_sub_hover;
    int menu_sub_scroll;
    Track menu_track;

    PlCtxItem pl_menu_items[8];
    int pl_menu_count;
    int pl_menu_hover;
    Playlist pl_menu_target;
    bool pl_menu_confirm_del;

    TextEdit new_pl_te;
    char rename_pl_id[64];

    /* Hover throttle state */
    bool last_in_lyrics_margin;

    /* Transient status pill */
    char toast[192];
    uint64_t toast_until_ms;
    bool toast_is_err;
};

static uint64_t now_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void show_toast(AppUi *ui, const char *msg, bool is_err) {
    str_copy(ui->toast, sizeof(ui->toast), msg);
    ui->toast_is_err = is_err;
    ui->toast_until_ms = now_mono_ms() + (is_err ? 4500ULL : 2600ULL);
    if (ui->win) wl_win_request_redraw(ui->win);
}

static void fmt_ms(uint32_t ms, char *out, size_t cap) {
    uint32_t secs = ms / 1000;
    uint32_t m = secs / 60;
    uint32_t s = secs % 60;
    snprintf(out, cap, "%u:%02u", m, s);
}

static void fmt_total_dur(const TrackList *tl, char *out, size_t cap) {
    uint64_t total_ms = 0;
    for (size_t i = 0; i < tl->count; i++) total_ms += tl->items[i].duration_ms;
    uint64_t mins = total_ms / 60000ULL;
    if (mins >= 60) snprintf(out, cap, "%llu hr %llu min", (unsigned long long)(mins / 60), (unsigned long long)(mins % 60));
    else snprintf(out, cap, "%llu min", (unsigned long long)mins);
}

static size_t utf8_glyph_count(const char *s) {
    size_t n = 0;
    if (!s) return 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if ((*p & 0xC0) != 0x80) n++;
    }
    return n;
}

static bool ci_contains(const char *hay, const char *needle) {
    if (!needle || !*needle) return true;
    if (!hay || !*hay) return false;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == nl) return true;
    }
    return false;
}

static bool track_matches_filter(const Track *t, const char *q) {
    if (!q || !*q) return true;
    return ci_contains(t->title, q) || ci_contains(t->artist, q) || ci_contains(t->album, q);
}

static int find_playlist_by_id(const AppUi *ui, const char *id) {
    for (size_t i = 0; i < ui->playlists.count; i++) {
        if (strcmp(ui->playlists.items[i].id, id) == 0) return (int)i;
    }
    return -1;
}

static const TrackList *active_raw_tracks(const AppUi *ui) {
    switch (ui->view) {
        case VIEW_LIKED:         return &ui->liked;
        case VIEW_RECENT:        return &ui->recent;
        case VIEW_PLAYLIST:
        case VIEW_ALBUM_DETAIL:
        case VIEW_ARTIST_DETAIL:
        case VIEW_RADIO:         return &ui->view_tracks;
        case VIEW_SEARCH:        return &ui->search_tracks;
        default:                 return NULL;
    }
}

/* Builds filtered + sorted view of current tracklist into temporary index array. */
typedef struct {
    const Track *items;
    SortCol col;
    bool desc;
} SortCtx;

static SortCtx g_sort_ctx;
static int cmp_track_idx(const void *a, const void *b) {
    size_t ia = *(const size_t *)a;
    size_t ib = *(const size_t *)b;
    const Track *ta = &g_sort_ctx.items[ia];
    const Track *tb = &g_sort_ctx.items[ib];
    int r = 0;
    if (g_sort_ctx.col == SORT_TITLE) r = strcasecmp(ta->title, tb->title);
    else if (g_sort_ctx.col == SORT_ALBUM) r = strcasecmp(ta->album, tb->album);
    else if (g_sort_ctx.col == SORT_DURATION) r = (ta->duration_ms > tb->duration_ms) - (ta->duration_ms < tb->duration_ms);
    else r = (ia > ib) - (ia < ib);
    return g_sort_ctx.desc ? -r : r;
}

static size_t *build_visible_indices(const AppUi *ui, const TrackList *tl, size_t *out_count) {
    *out_count = 0;
    if (!tl || tl->count == 0) return NULL;
    size_t *idx = malloc(tl->count * sizeof(size_t));
    if (!idx) return NULL;
    const char *q = (ui->view != VIEW_SEARCH) ? ui->filter_te.buf : "";
    size_t n = 0;
    for (size_t i = 0; i < tl->count; i++) {
        if (track_matches_filter(&tl->items[i], q)) idx[n++] = i;
    }
    if (ui->sort_col != SORT_DEFAULT && n > 1) {
        g_sort_ctx.items = tl->items;
        g_sort_ctx.col = ui->sort_col;
        g_sort_ctx.desc = ui->sort_desc;
        qsort(idx, n, sizeof(size_t), cmp_track_idx);
    }
    *out_count = n;
    return idx;
}

static void reload_db_library(AppUi *ui) {
    db_load_liked(ui->db, &ui->liked);
    db_load_albums(ui->db, &ui->albums);
    db_load_artists(ui->db, &ui->artists);
    db_load_playlists(ui->db, &ui->playlists);
    db_load_recent(ui->db, &ui->recent);
    if (ui->player.has_track) {
        ui->player.current.liked = db_is_liked(ui->db, ui->player.current.id);
    }
    if (ui->view == VIEW_PLAYLIST && ui->view_id[0]) {
        db_load_playlist_tracks(ui->db, ui->view_id, &ui->view_tracks);
        int pi = find_playlist_by_id(ui, ui->view_id);
        if (pi >= 0) {
            str_copy(ui->view_title, sizeof(ui->view_title), ui->playlists.items[pi].name);
            str_copy(ui->view_cover, sizeof(ui->view_cover), ui->playlists.items[pi].cover_url);
        }
    }
}

static void trigger_local_search(AppUi *ui);

static void track_list_clone(const TrackList *src, TrackList *dst) {
    track_list_free(dst);
    if (!src || src->count == 0) return;
    dst->items = malloc(src->count * sizeof(Track));
    if (!dst->items) return;
    memcpy(dst->items, src->items, src->count * sizeof(Track));
    dst->count = src->count;
    dst->cap = src->count;
}

static void album_list_clone(const AlbumList *src, AlbumList *dst) {
    album_list_free(dst);
    if (!src || src->count == 0) return;
    dst->items = malloc(src->count * sizeof(Album));
    if (!dst->items) return;
    memcpy(dst->items, src->items, src->count * sizeof(Album));
    dst->count = src->count;
    dst->cap = src->count;
}

static AlbumCacheEntry *album_cache_find(AppUi *ui, const char *id) {
    if (!id || !*id) return NULL;
    for (int i = 0; i < ALBUM_CACHE_CAP; i++) {
        if (ui->album_cache[i].id[0] && strcmp(ui->album_cache[i].id, id) == 0) {
            ui->album_cache[i].tick = ++ui->cache_tick;
            return &ui->album_cache[i];
        }
    }
    return NULL;
}

static void album_cache_put(AppUi *ui, const Album *a, const TrackList *tracks) {
    if (!a || !a->id[0] || !tracks || tracks->count == 0) return;
    int slot = -1;
    for (int i = 0; i < ALBUM_CACHE_CAP; i++) {
        if (ui->album_cache[i].id[0] && strcmp(ui->album_cache[i].id, a->id) == 0) { slot = i; break; }
        if (slot < 0 && !ui->album_cache[i].id[0]) slot = i;
    }
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < ALBUM_CACHE_CAP; i++)
            if (ui->album_cache[i].tick < ui->album_cache[slot].tick) slot = i;
    }
    AlbumCacheEntry *e = &ui->album_cache[slot];
    str_copy(e->id, sizeof(e->id), a->id);
    e->tick = ++ui->cache_tick;
    e->album = *a;
    track_list_clone(tracks, &e->tracks);
}

static ArtistCacheEntry *artist_cache_find(AppUi *ui, const char *id) {
    if (!id || !*id) return NULL;
    for (int i = 0; i < ARTIST_CACHE_CAP; i++) {
        if (ui->artist_cache[i].id[0] && strcmp(ui->artist_cache[i].id, id) == 0) {
            ui->artist_cache[i].tick = ++ui->cache_tick;
            return &ui->artist_cache[i];
        }
    }
    return NULL;
}

static void artist_cache_put(AppUi *ui, const Artist *a, const TrackList *tracks,
                             const AlbumList *albums, bool daemon_loaded) {
    if (!a || !a->id[0]) return;
    int slot = -1;
    for (int i = 0; i < ARTIST_CACHE_CAP; i++) {
        if (ui->artist_cache[i].id[0] && strcmp(ui->artist_cache[i].id, a->id) == 0) { slot = i; break; }
        if (slot < 0 && !ui->artist_cache[i].id[0]) slot = i;
    }
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < ARTIST_CACHE_CAP; i++)
            if (ui->artist_cache[i].tick < ui->artist_cache[slot].tick) slot = i;
    }
    ArtistCacheEntry *e = &ui->artist_cache[slot];
    str_copy(e->id, sizeof(e->id), a->id);
    e->tick = ++ui->cache_tick;
    e->artist = *a;
    e->daemon_loaded = daemon_loaded;
    track_list_clone(tracks, &e->tracks);
    album_list_clone(albums, &e->albums);
}

static RadioCacheEntry *radio_cache_find(AppUi *ui, const char *seed_uri) {
    if (!seed_uri || !*seed_uri) return NULL;
    for (int i = 0; i < RADIO_CACHE_CAP; i++) {
        if (ui->radio_cache[i].seed_uri[0] && strcmp(ui->radio_cache[i].seed_uri, seed_uri) == 0) {
            ui->radio_cache[i].tick = ++ui->cache_tick;
            return &ui->radio_cache[i];
        }
    }
    return NULL;
}

static void radio_cache_put(AppUi *ui, const char *seed_uri, const char *radio_uri,
                            const char *title, const char *cover_url, const TrackList *tracks) {
    if (!seed_uri || !*seed_uri || !tracks || tracks->count == 0) return;
    int slot = -1;
    for (int i = 0; i < RADIO_CACHE_CAP; i++) {
        if (ui->radio_cache[i].seed_uri[0] && strcmp(ui->radio_cache[i].seed_uri, seed_uri) == 0) { slot = i; break; }
        if (slot < 0 && !ui->radio_cache[i].seed_uri[0]) slot = i;
    }
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < RADIO_CACHE_CAP; i++)
            if (ui->radio_cache[i].tick < ui->radio_cache[slot].tick) slot = i;
    }
    RadioCacheEntry *e = &ui->radio_cache[slot];
    str_copy(e->seed_uri, sizeof(e->seed_uri), seed_uri);
    str_copy(e->radio_uri, sizeof(e->radio_uri), radio_uri ? radio_uri : "");
    str_copy(e->title, sizeof(e->title), title ? title : "");
    str_copy(e->cover_url, sizeof(e->cover_url), cover_url ? cover_url : "");
    e->tick = ++ui->cache_tick;
    track_list_clone(tracks, &e->tracks);
}

static bool lyrics_btn_available(const AppUi *ui) {
    if (ui->view == VIEW_LYRICS) return true;
    if (!ui->player.has_track) return false;
    return ui->lyrics_loading || (ui->lyrics.count > 0 && !ui->lyrics.instrumental);
}

static void ensure_lyrics_for_current(AppUi *ui) {
    if (!ui->player.has_track || !ui->player.current.id[0]) {
        lyric_doc_free(&ui->lyrics);
        ui->lyrics_track_id[0] = '\0';
        ui->lyrics_loading = false;
        ui->lyrics_fetch_pending = false;
        ui->lyrics_defer_until_ms = 0;
        ui->lyrics_last_active = -2;
        return;
    }
    if (strcmp(ui->lyrics_track_id, ui->player.current.id) == 0) {
        if (ui->lyrics_fetch_pending) {
            if (ui->view == VIEW_LYRICS) {
                ui->lyrics_fetch_pending = false;
                ui->lyrics_defer_until_ms = 0;
                ipc_get_lyrics(ui->ipc, ui->lyrics_track_id);
            } else if (ui->lyrics_defer_until_ms == 0 && ui->player.mode != PMODE_LOADING) {
                ui->lyrics_defer_until_ms = now_mono_ms() + 650ULL;
            }
        }
        return;
    }

    str_copy(ui->lyrics_track_id, sizeof(ui->lyrics_track_id), ui->player.current.id);
    lyric_doc_free(&ui->lyrics);
    if (ui->view == VIEW_LYRICS) ui->scroll_y = ui->target_scroll_y = 0.0;
    ui->lyrics_user_scrolled = false;
    ui->lyrics_last_active = -2;

    if (db_load_lyrics(ui->db, ui->lyrics_track_id, &ui->lyrics)) {
        ui->lyrics_loading = false;
        ui->lyrics_fetch_pending = false;
        ui->lyrics_defer_until_ms = 0;
    } else if (ui->view == VIEW_LYRICS) {
        ui->lyrics_loading = true;
        ui->lyrics_fetch_pending = false;
        ui->lyrics_defer_until_ms = 0;
        ipc_get_lyrics(ui->ipc, ui->lyrics_track_id);
    } else {
        /* Defer network lyrics lookup until track playback settles so SpLyrics::get / LRCLIB
         * never contend with track metadata, CDN audio fetches, or rapid track skipping. */
        ui->lyrics_loading = true;
        ui->lyrics_fetch_pending = true;
        ui->lyrics_defer_until_ms = (ui->player.mode == PMODE_LOADING) ? 0 : (now_mono_ms() + 650ULL);
    }
}

static int lyrics_active_index(const AppUi *ui) {
    if (!ui->lyrics.synced || ui->lyrics.count == 0) return -1;
    uint32_t pos = player_state_live_pos_ms(&ui->player);
    uint32_t probe = pos + 180U;
    int act = -1;
    for (size_t i = 0; i < ui->lyrics.count; i++) {
        if (ui->lyrics.lines[i].start_ms <= probe) act = (int)i;
        else break;
    }
    return act;
}

static void nav_load_view(AppUi *ui, ViewKind kind, const char *id, const char *title, bool push_hist) {
    /* Save scroll position (and search query) on current history entry before navigating away */
    if (ui->hist_pos >= 0 && ui->hist_pos < ui->hist_count) {
        if (push_hist) ui->hist[ui->hist_pos].scroll_y = ui->scroll_y;
        if (ui->view == VIEW_SEARCH) {
            str_copy(ui->hist[ui->hist_pos].query, sizeof(ui->hist[ui->hist_pos].query), ui->filter_te.buf);
        }
    }

    double restore_scroll = (!push_hist && ui->hist_pos >= 0 && ui->hist_pos < ui->hist_count && kind != VIEW_LYRICS)
                            ? ui->hist[ui->hist_pos].scroll_y : 0.0;

    ui->view = kind;
    str_copy(ui->view_id, sizeof(ui->view_id), id ? id : "");
    str_copy(ui->view_title, sizeof(ui->view_title), title ? title : "");
    ui->view_cover[0] = '\0';
    ui->scroll_y = restore_scroll;
    ui->target_scroll_y = restore_scroll;
    ui->sel_idx = -1;
    ui->sort_col = SORT_DEFAULT;
    ui->sort_desc = false;
    ui->overlay = OV_NONE;
    ui->confirm_clear_queue = false;
    ui->artist_daemon_loaded = false;
    ui->artist_fallback_tried = false;
    ui->radio_loading = false;
    ui->album_artist_w = 0.0;

    if (kind != VIEW_SEARCH) {
        te_clear(&ui->filter_te);
        ui->filter_focused = false;
    }

    if (push_hist) {
        if (ui->hist_pos + 1 < ui->hist_count) ui->hist_count = ui->hist_pos + 1;
        if (ui->hist_count >= MAX_NAV_HIST) {
            memmove(&ui->hist[0], &ui->hist[1], (MAX_NAV_HIST - 1) * sizeof(NavEntry));
            ui->hist_count = MAX_NAV_HIST - 1;
        }
        NavEntry *e = &ui->hist[ui->hist_count++];
        memset(e, 0, sizeof(*e));
        e->kind = kind;
        str_copy(e->id, sizeof(e->id), ui->view_id);
        str_copy(e->title, sizeof(e->title), ui->view_title);
        ui->hist_pos = ui->hist_count - 1;
    }

    switch (kind) {
    case VIEW_LIKED:
        str_copy(ui->view_title, sizeof(ui->view_title), "Liked Songs");
        if (ui->liked.count > 0) str_copy(ui->view_cover, sizeof(ui->view_cover), ui->liked.items[0].cover_url);
        break;
    case VIEW_RECENT:
        str_copy(ui->view_title, sizeof(ui->view_title), "Recent");
        if (ui->recent.count > 0) str_copy(ui->view_cover, sizeof(ui->view_cover), ui->recent.items[0].cover_url);
        break;
    case VIEW_ALBUMS:
        str_copy(ui->view_title, sizeof(ui->view_title), "Albums");
        break;
    case VIEW_ARTISTS:
        str_copy(ui->view_title, sizeof(ui->view_title), "Artists");
        break;
    case VIEW_QUEUE:
        str_copy(ui->view_title, sizeof(ui->view_title), "Queue");
        break;
    case VIEW_LYRICS:
        str_copy(ui->view_title, sizeof(ui->view_title), "Lyrics");
        ui->lyrics_user_scrolled = false;
        ui->lyrics_last_active = -2;
        ensure_lyrics_for_current(ui);
        break;
    case VIEW_SEARCH: {
        str_copy(ui->view_title, sizeof(ui->view_title), "Search");
        const char *saved_q = (!push_hist && ui->hist_pos >= 0 && ui->hist_pos < ui->hist_count)
                              ? ui->hist[ui->hist_pos].query : "";
        if (saved_q[0]) {
            te_set(&ui->filter_te, saved_q);
            ui->filter_focused = false;
            bool cache_matches = (strcmp(ui->last_search_query, saved_q) == 0) &&
                                 (ui->search_tracks.count > 0 || ui->search_albums.count > 0 ||
                                  ui->search_artists.count > 0 || ui->search_playlists.count > 0);
            if (!cache_matches) {
                trigger_local_search(ui);
                ui->search_debounce_pending = false;
                api_search(ui->api, saved_q, 0);
            }
        } else {
            if (push_hist) te_clear(&ui->filter_te);
            ui->filter_focused = true;
        }
        break;
    }
    case VIEW_PLAYLIST: {
        int pi = find_playlist_by_id(ui, ui->view_id);
        const char *snap = "";
        if (pi >= 0) {
            ui->view_playlist = ui->playlists.items[pi];
            ui->view_playlist_saved = true;
            str_copy(ui->view_title, sizeof(ui->view_title), ui->view_playlist.name);
            str_copy(ui->view_cover, sizeof(ui->view_cover), ui->view_playlist.cover_url);
            snap = ui->view_playlist.snapshot_id;
            db_load_playlist_tracks(ui->db, ui->view_id, &ui->view_tracks);
            if (ui->view_tracks.count == 0 || db_playlist_needs_sync(ui->db, ui->view_id, snap)) {
                api_fetch_playlist_tracks(ui->api, ui->view_id, snap, false);
            }
        } else {
            if (strcmp(ui->view_playlist.id, ui->view_id) != 0) {
                memset(&ui->view_playlist, 0, sizeof(ui->view_playlist));
                str_copy(ui->view_playlist.id, sizeof(ui->view_playlist.id), ui->view_id);
                str_copy(ui->view_playlist.name, sizeof(ui->view_playlist.name), ui->view_title);
                track_list_free(&ui->view_tracks);
                api_fetch_playlist_tracks(ui->api, ui->view_id, "", false);
            } else {
                str_copy(ui->view_title, sizeof(ui->view_title), ui->view_playlist.name);
                str_copy(ui->view_cover, sizeof(ui->view_cover), ui->view_playlist.cover_url);
                if (ui->view_tracks.count == 0) {
                    api_fetch_playlist_tracks(ui->api, ui->view_id, "", false);
                } else {
                    db_mark_liked_flags(ui->db, &ui->view_tracks);
                }
            }
            ui->view_playlist_saved = db_is_playlist_saved(ui->db, ui->view_id);
        }
        break;
    }
    case VIEW_ALBUM_DETAIL: {
        AlbumCacheEntry *ce = album_cache_find(ui, ui->view_id);
        if (ce) {
            ui->view_album = ce->album;
            ui->view_album.saved = db_is_album_saved(ui->db, ui->view_id);
            if (ui->view_album.name[0]) str_copy(ui->view_title, sizeof(ui->view_title), ui->view_album.name);
            track_list_clone(&ce->tracks, &ui->view_tracks);
            db_mark_liked_flags(ui->db, &ui->view_tracks);
        } else {
            track_list_free(&ui->view_tracks);
            memset(&ui->view_album, 0, sizeof(ui->view_album));
            str_copy(ui->view_album.id, sizeof(ui->view_album.id), ui->view_id);
            str_copy(ui->view_album.name, sizeof(ui->view_album.name), ui->view_title);
            ui->view_album.saved = db_is_album_saved(ui->db, ui->view_id);
            api_fetch_album(ui->api, ui->view_id);
        }
        break;
    }
    case VIEW_ARTIST_DETAIL: {
        ArtistCacheEntry *ce = artist_cache_find(ui, ui->view_id);
        if (ce) {
            ui->view_artist = ce->artist;
            ui->view_artist.followed = db_is_artist_followed(ui->db, ui->view_id);
            ui->artist_daemon_loaded = ce->daemon_loaded;
            if (ui->view_artist.name[0]) str_copy(ui->view_title, sizeof(ui->view_title), ui->view_artist.name);
            track_list_clone(&ce->tracks, &ui->view_tracks);
            db_mark_liked_flags(ui->db, &ui->view_tracks);
            album_list_clone(&ce->albums, &ui->artist_albums);
            for (size_t i = 0; i < ui->artist_albums.count; i++)
                ui->artist_albums.items[i].saved = db_is_album_saved(ui->db, ui->artist_albums.items[i].id);
        } else {
            track_list_free(&ui->view_tracks);
            album_list_free(&ui->artist_albums);
            memset(&ui->view_artist, 0, sizeof(ui->view_artist));
            str_copy(ui->view_artist.id, sizeof(ui->view_artist.id), ui->view_id);
            str_copy(ui->view_artist.name, sizeof(ui->view_artist.name), ui->view_title);
            ui->view_artist.followed = db_is_artist_followed(ui->db, ui->view_id);
            for (size_t i = 0; i < ui->artists.count; i++) {
                if (strcmp(ui->artists.items[i].id, ui->view_id) == 0) {
                    str_copy(ui->view_artist.cover_url, sizeof(ui->view_artist.cover_url),
                             ui->artists.items[i].cover_url);
                    if (!ui->view_artist.name[0])
                        str_copy(ui->view_artist.name, sizeof(ui->view_artist.name), ui->artists.items[i].name);
                    break;
                }
            }
            /* Use librespot daemon exclusively first (zero Web API quota burn); fallback only on error */
            ipc_get_artist_profile(ui->ipc, ui->view_id);
        }
        break;
    }
    case VIEW_RADIO: {
        RadioCacheEntry *ce = radio_cache_find(ui, ui->view_id);
        if (ce) {
            str_copy(ui->radio_uri, sizeof(ui->radio_uri), ce->radio_uri);
            if (ce->title[0]) str_copy(ui->view_title, sizeof(ui->view_title), ce->title);
            str_copy(ui->view_cover, sizeof(ui->view_cover), ce->cover_url);
            track_list_clone(&ce->tracks, &ui->view_tracks);
            db_mark_liked_flags(ui->db, &ui->view_tracks);
            ui->radio_loading = false;
        } else {
            track_list_free(&ui->view_tracks);
            ui->radio_uri[0] = '\0';
            ui->radio_loading = true;
            char seed_title[160];
            str_copy(seed_title, sizeof(seed_title), title ? title : "");
            size_t tl = strlen(seed_title);
            if (tl > 0 && !(tl >= 6 && strcmp(seed_title + tl - 6, " Radio") == 0)) {
                snprintf(ui->view_title, sizeof(ui->view_title), "%.180s Radio", seed_title);
            } else if (tl == 0) {
                str_copy(ui->view_title, sizeof(ui->view_title), "Song Radio");
            }
            ipc_get_song_radio(ui->ipc, ui->view_id, seed_title);
        }
        break;
    }
    }

    malloc_trim(0);
    if (ui->win) wl_win_request_redraw(ui->win);
}

static void nav_back(AppUi *ui) {
    if (ui->hist_pos > 0) {
        ui->hist[ui->hist_pos].scroll_y = ui->scroll_y;
        if (ui->view == VIEW_SEARCH) {
            str_copy(ui->hist[ui->hist_pos].query, sizeof(ui->hist[ui->hist_pos].query), ui->filter_te.buf);
        }
        ui->hist_pos--;
        NavEntry e = ui->hist[ui->hist_pos];
        nav_load_view(ui, e.kind, e.id, e.title, false);
    }
}

static void nav_forward(AppUi *ui) {
    if (ui->hist_pos + 1 < ui->hist_count) {
        ui->hist[ui->hist_pos].scroll_y = ui->scroll_y;
        if (ui->view == VIEW_SEARCH) {
            str_copy(ui->hist[ui->hist_pos].query, sizeof(ui->hist[ui->hist_pos].query), ui->filter_te.buf);
        }
        ui->hist_pos++;
        NavEntry e = ui->hist[ui->hist_pos];
        nav_load_view(ui, e.kind, e.id, e.title, false);
    }
}

static void play_from_active_list(AppUi *ui, const TrackList *tl, size_t *vis, size_t vis_n,
                                  size_t vis_idx, bool random_start) {
    if (!tl || !vis || vis_idx >= vis_n) return;
    TrackList ctx = {0};
    for (size_t i = 0; i < vis_n; i++) track_list_push(&ctx, &tl->items[vis[i]]);

    char curi[96] = {0};
    if (ui->view == VIEW_PLAYLIST && ui->view_id[0])
        snprintf(curi, sizeof(curi), "spotify:playlist:%s", ui->view_id);
    else if (ui->view == VIEW_ALBUM_DETAIL && ui->view_id[0])
        snprintf(curi, sizeof(curi), "spotify:album:%s", ui->view_id);
    else if (ui->view == VIEW_ARTIST_DETAIL && ui->view_id[0])
        snprintf(curi, sizeof(curi), "spotify:artist:%s", ui->view_id);
    else if (ui->view == VIEW_RADIO && ui->radio_uri[0])
        str_copy(curi, sizeof(curi), ui->radio_uri);
    else if (ui->view == VIEW_LIKED)
        str_copy(curi, sizeof(curi), "spotify:user:liked");
    else if (ui->view == VIEW_RECENT)
        str_copy(curi, sizeof(curi), "spotify:user:recent");

    if (random_start) ipc_play_context_shuffled(ui->ipc, curi, &ctx);
    else ipc_play_context(ui->ipc, curi, &ctx, vis_idx);
    track_list_free(&ctx);
}

static void open_playlist_menu(AppUi *ui, const Playlist *p, double x, double y) {
    ui->pl_menu_target = *p;
    ui->pl_menu_count = 0;
    ui->pl_menu_hover = -1;
    ui->pl_menu_confirm_del = false;

    PlCtxItem *m = ui->pl_menu_items;
    int n = 0;
    m[n++] = (PlCtxItem){ "Play", PMACT_PLAY, false, false };
    m[n++] = (PlCtxItem){ "Shuffle", PMACT_SHUFFLE, true, false };
    if (p->owned) m[n++] = (PlCtxItem){ "Rename", PMACT_RENAME, false, false };
    m[n++] = (PlCtxItem){ "", PMACT_DELETE, true, true };
    str_copy(m[n - 1].label, sizeof(m[n - 1].label),
             p->owned ? "Delete Playlist" : "Remove from Library");
    m[n++] = (PlCtxItem){ "Copy Spotify Link", PMACT_COPY_LINK, false, false };
    ui->pl_menu_count = n;

    double mw = 196.0;
    double mh = 12.0;
    for (int i = 0; i < n; i++) mh += 28.0 + (m[i].sep ? 9.0 : 0.0);
    if (x + mw > ui->lw - 10.0) x = ui->lw - mw - 10.0;
    if (y + mh > ui->lh - PLAYER_H - 10.0) y = ui->lh - PLAYER_H - mh - 10.0;
    if (x < 10.0) x = 10.0;
    if (y < TOPBAR_H + 6.0) y = TOPBAR_H + 6.0;
    ui->menu_x = x;
    ui->menu_y = y;
    ui->overlay = OV_PLAYLIST_MENU;
    if (ui->win) wl_win_request_redraw(ui->win);
}

static void play_sidebar_playlist(AppUi *ui, const Playlist *p, bool shuffle) {
    TrackList tl = {0};
    db_load_playlist_tracks(ui->db, p->id, &tl);
    if (tl.count > 0) {
        char curi[96];
        snprintf(curi, sizeof(curi), "spotify:playlist:%s", p->id);
        if (shuffle) {
            ipc_set_shuffle(ui->ipc, true);
            ipc_play_context_shuffled(ui->ipc, curi, &tl);
        } else {
            ipc_play_context(ui->ipc, curi, &tl, 0);
        }
        track_list_free(&tl);
    } else {
        str_copy(ui->pending_pl_play_id, sizeof(ui->pending_pl_play_id), p->id);
        ui->pending_pl_shuffle = shuffle;
        api_fetch_playlist_tracks(ui->api, p->id, p->snapshot_id, false);
        show_toast(ui, "Loading playlist...", false);
    }
}

static void exec_playlist_menu_action(AppUi *ui, PlMenuAct act) {
    Playlist p = ui->pl_menu_target;
    if (act == PMACT_DELETE && !ui->pl_menu_confirm_del) {
        ui->pl_menu_confirm_del = true;
        for (int i = 0; i < ui->pl_menu_count; i++) {
            if (ui->pl_menu_items[i].act == PMACT_DELETE) {
                str_copy(ui->pl_menu_items[i].label, sizeof(ui->pl_menu_items[i].label),
                         p.owned ? "Confirm delete?" : "Confirm remove?");
            }
        }
        if (ui->win) wl_win_request_redraw(ui->win);
        return;
    }

    ui->overlay = OV_NONE;
    ui->pl_menu_confirm_del = false;
    switch (act) {
    case PMACT_PLAY:
        play_sidebar_playlist(ui, &p, false);
        break;
    case PMACT_SHUFFLE:
        play_sidebar_playlist(ui, &p, true);
        break;
    case PMACT_RENAME:
        str_copy(ui->rename_pl_id, sizeof(ui->rename_pl_id), p.id);
        te_set(&ui->new_pl_te, p.name);
        te_select_all(&ui->new_pl_te);
        ui->overlay = OV_RENAME_PLAYLIST;
        break;
    case PMACT_DELETE:
        api_toggle_follow_playlist(ui->api, &p, false);
        break;
    case PMACT_COPY_LINK: {
        char link[128];
        snprintf(link, sizeof(link), "https://open.spotify.com/playlist/%s", p.id);
        if (ui->win) wl_win_set_clipboard_text(ui->win, link);
        show_toast(ui, "Copied Spotify link", false);
        break;
    }
    }
    if (ui->win) wl_win_request_redraw(ui->win);
}

static void open_track_menu(AppUi *ui, const Track *t, double x, double y) {
    ui->menu_track = *t;
    ui->menu_count = 0;
    ui->menu_hover = -1;
    ui->menu_sub_kind = SUB_NONE;
    ui->menu_sub_hover = -1;
    ui->menu_sub_scroll = 0;

    ArtistRef arefs[MAX_ARTIST_REFS];
    int n_art = split_artist_refs(t->artist, t->artist_id, t->artist_parts, t->artist_ids, arefs, MAX_ARTIST_REFS);

    CtxItem *m = ui->menu_items;
    int n = 0;
    m[n++] = (CtxItem){ "Play", "", MACT_PLAY, false, false, false };
    m[n++] = (CtxItem){ "Play Next", "", MACT_PLAY_NEXT, false, false, false };
    m[n++] = (CtxItem){ "Add to Queue", "Q", MACT_ADD_QUEUE, true, false, false };
    m[n++] = (CtxItem){ "", "L", MACT_TOGGLE_LIKE, false, false, false };
    str_copy(m[n - 1].label, sizeof(m[n - 1].label),
             t->liked ? "Remove from Liked" : "Save to Liked");
    m[n++] = (CtxItem){ "Add to Playlist", "", MACT_ADD_PL_SUB, false, true, false };

    /* If inside an owned playlist, offer Remove from Playlist */
    if (ui->view == VIEW_PLAYLIST && ui->view_id[0]) {
        int pi = find_playlist_by_id(ui, ui->view_id);
        if (pi >= 0 && ui->playlists.items[pi].owned) {
            m[n++] = (CtxItem){ "Remove from Playlist", "", MACT_REM_FROM_PL, false, false, true };
        }
    }
    m[n - 1].sep = true;
    if (t->uri[0])      m[n++] = (CtxItem){ "Go to Song Radio", "", MACT_SONG_RADIO, false, false, false };
    if (t->album_id[0]) m[n++] = (CtxItem){ "Go to Album", "", MACT_GO_ALBUM, false, false, false };
    if (n_art > 1)      m[n++] = (CtxItem){ "Go to Artist", "", MACT_GO_ARTIST_SUB, false, true, false };
    else if (t->artist_id[0]) m[n++] = (CtxItem){ "Go to Artist", "", MACT_GO_ARTIST, false, false, false };
    m[n++] = (CtxItem){ "Copy Spotify Link", "", MACT_COPY_LINK, false, false, false };
    ui->menu_count = n;

    double mw = 216.0;
    double mh = 12.0;
    for (int i = 0; i < n; i++) mh += 28.0 + (m[i].sep ? 9.0 : 0.0);
    if (x + mw > ui->lw - 10.0) x = ui->lw - mw - 10.0;
    if (y + mh > ui->lh - PLAYER_H - 10.0) y = ui->lh - PLAYER_H - mh - 10.0;
    if (x < 10.0) x = 10.0;
    if (y < TOPBAR_H + 6.0) y = TOPBAR_H + 6.0;
    ui->menu_x = x;
    ui->menu_y = y;
    ui->overlay = OV_TRACK_MENU;
    if (ui->win) wl_win_request_redraw(ui->win);
}

static void exec_menu_action(AppUi *ui, MenuAct act) {
    Track t = ui->menu_track;
    ui->overlay = OV_NONE;
    switch (act) {
    case MACT_PLAY:
        ipc_play_track(ui->ipc, &t);
        break;
    case MACT_PLAY_NEXT:
        ipc_queue_track(ui->ipc, &t, true);
        show_toast(ui, "Playing next", false);
        break;
    case MACT_ADD_QUEUE:
        ipc_queue_track(ui->ipc, &t, false);
        show_toast(ui, "Added to queue", false);
        break;
    case MACT_TOGGLE_LIKE:
        api_toggle_like(ui->api, &t, !t.liked);
        break;
    case MACT_REM_FROM_PL:
        if (ui->view == VIEW_PLAYLIST && ui->view_id[0]) {
            api_remove_from_playlist(ui->api, ui->view_id, t.uri);
        }
        break;
    case MACT_SONG_RADIO:
        if (t.uri[0]) nav_load_view(ui, VIEW_RADIO, t.uri, t.title, true);
        break;
    case MACT_GO_ALBUM:
        if (t.album_id[0]) nav_load_view(ui, VIEW_ALBUM_DETAIL, t.album_id, t.album, true);
        break;
    case MACT_GO_ARTIST:
        if (t.artist_id[0]) {
            ArtistRef refs[MAX_ARTIST_REFS];
            int nr = split_artist_refs(t.artist, t.artist_id, t.artist_parts, t.artist_ids, refs, MAX_ARTIST_REFS);
            nav_load_view(ui, VIEW_ARTIST_DETAIL,
                          (nr > 0 && refs[0].id[0]) ? refs[0].id : t.artist_id,
                          (nr > 0 && refs[0].name[0]) ? refs[0].name : t.artist, true);
        }
        break;
    case MACT_COPY_LINK: {
        char link[128];
        snprintf(link, sizeof(link), "https://open.spotify.com/track/%s", t.id);
        if (ui->win) wl_win_set_clipboard_text(ui->win, link);
        show_toast(ui, "Copied Spotify link", false);
        break;
    }
    case MACT_ADD_PL_SUB:
    case MACT_GO_ARTIST_SUB:
        break;
    }
    if (ui->win) wl_win_request_redraw(ui->win);
}

static bool pt_in(double x, double y, double rx, double ry, double rw, double rh) {
    return x >= rx && x <= rx + rw && y >= ry && y <= ry + rh;
}

/* ==================== DRAWING ==================== */

static void topbar_layout(const AppUi *ui, double *gear_x, double *ref_x,
                          double *gx, double *lx, double *search_r) {
    double rx = ui->lw - 14.0;
    double g_btn = rx - 24.0;
    double r_btn = g_btn - 30.0;
    double sr = r_btn - 10.0;
    double l_btn = 0.0, gr_btn = 0.0;
    if (ui->view == VIEW_ALBUMS || ui->view == VIEW_ARTISTS) {
        l_btn = sr - 26.0;
        gr_btn = l_btn - 28.0;
        sr = gr_btn - 14.0;
    }
    if (gear_x) *gear_x = g_btn;
    if (ref_x) *ref_x = r_btn;
    if (gx) *gx = gr_btn;
    if (lx) *lx = l_btn;
    if (search_r) *search_r = sr;
}

static void settings_popover_rect(const AppUi *ui, double *px, double *py, double *pw, double *ph) {
    double w = 320.0, h = 228.0;
    double x = ui->lw - w - 12.0;
    if (x < 12.0) x = 12.0;
    double y = TOPBAR_H + 6.0;
    if (px) *px = x;
    if (py) *py = y;
    if (pw) *pw = w;
    if (ph) *ph = h;
}

static void draw_topbar(AppUi *ui, cairo_t *cr) {
    Theme *th = &ui->ren.theme;
    double ty = TOPBAR_H * 0.5;
    cr_hline(cr, 0, ui->lw, TOPBAR_H, th->border);

    bool can_b = ui->hist_pos > 0;
    bool can_f = ui->hist_pos + 1 < ui->hist_count;
    bool hov_b = can_b && pt_in(ui->mx, ui->my, 8, 7, 26, 28);
    bool hov_f = can_f && pt_in(ui->mx, ui->my, 34, 7, 26, 28);
    if (hov_b) cr_fill_rounded(cr, 8, 7, 26, 28, 6.0, th->surface_hover);
    if (hov_f) cr_fill_rounded(cr, 34, 7, 26, 28, 6.0, th->surface_hover);
    cr_draw_glyph(cr, GLYPH_BACK, 21, ty, 10.0, can_b ? (hov_b ? th->fg_bright : th->fg) : th->dim);
    cr_draw_glyph(cr, GLYPH_FORWARD, 47, ty, 10.0, can_f ? (hov_f ? th->fg_bright : th->fg) : th->dim);

    double gear_x, ref_x, gx, lx, search_r;
    topbar_layout(ui, &gear_x, &ref_x, &gx, &lx, &search_r);

    /* Breadcrumb */
    double bx = 70.0;
    const char *sec = NULL;
    if (ui->view == VIEW_PLAYLIST) sec = "Playlists";
    else if (ui->view == VIEW_ALBUM_DETAIL) sec = "Albums";
    else if (ui->view == VIEW_ARTIST_DETAIL) sec = "Artists";
    else if (ui->view == VIEW_RADIO) sec = "Radio";

    double right_lim = search_r - ((ui->filter_focused || ui->filter_te.len > 0) ? 228.0 : 92.0);
    if (sec) {
        double sw = cr_text_width(&ui->ren, cr, 12.5, false, sec);
        cr_draw_text(&ui->ren, cr, bx, ty, 0, 12.5, false, th->muted, ALIGN_LEFT, sec);
        bx += sw + 10.0;
        cr_draw_text(&ui->ren, cr, bx, ty, 0, 12.5, false, th->dim, ALIGN_LEFT, "/");
        bx += 16.0;
    }
    double max_bw = right_lim - bx;
    if (max_bw > 40.0) {
        cr_draw_text(&ui->ren, cr, bx, ty, max_bw, 12.5, true, th->fg_bright, ALIGN_LEFT, ui->view_title);
    }

    /* Settings popover button */
    bool hov_gear = pt_in(ui->mx, ui->my, gear_x, 7, 26, 28);
    if (hov_gear || ui->overlay == OV_SETTINGS)
        cr_fill_rounded(cr, gear_x, 7, 26, 28, 6.0, th->surface_hover);
    cr_draw_glyph(cr, GLYPH_GEAR, gear_x + 13, ty, 11.5,
                  (hov_gear || ui->overlay == OV_SETTINGS) ? th->fg_bright : th->muted);

    /* Refresh / Sync button */
    bool hov_ref = pt_in(ui->mx, ui->my, ref_x, 7, 26, 28);
    if (hov_ref) cr_fill_rounded(cr, ref_x, 7, 26, 28, 6.0, th->surface_hover);
    cr_draw_glyph(cr, GLYPH_REFRESH, ref_x + 13, ty, 11.5,
                  api_is_busy(ui->api) ? th->accent : (hov_ref ? th->fg_bright : th->muted));

    /* Grid/List toggle when on Albums or Artists */
    if (ui->view == VIEW_ALBUMS || ui->view == VIEW_ARTISTS) {
        bool hov_g = pt_in(ui->mx, ui->my, gx, 8, 24, 26);
        bool hov_l = pt_in(ui->mx, ui->my, lx, 8, 24, 26);
        if (!ui->view_grid || hov_l) cr_fill_rounded(cr, lx, 8, 24, 26, 5.0, th->surface_hover);
        if (ui->view_grid || hov_g)  cr_fill_rounded(cr, gx, 8, 24, 26, 5.0, th->surface_hover);
        cr_draw_glyph(cr, GLYPH_GRID, gx + 12, ty, 11.0, (ui->view_grid || hov_g) ? th->fg_bright : th->muted);
        cr_draw_glyph(cr, GLYPH_LIST, lx + 12, ty, 11.0, (!ui->view_grid || hov_l) ? th->fg_bright : th->muted);
    }

    /* Search / Filter trigger (quiet borderless at rest, crisp surface + 1px border ONLY when focused/typing) */
    if (ui->filter_focused || ui->filter_te.len > 0) {
        double fw = 216.0;
        double fx = search_r - fw;
        cr_fill_rounded(cr, fx, 7, fw, 28, 6.0, th->surface);
        cr_stroke_rounded(cr, fx, 7, fw, 28, 6.0, 1.0, ui->filter_focused ? th->border_strong : th->border);
        cr_draw_glyph(cr, GLYPH_SEARCH, fx + 14, ty, 10.0, th->muted);
        if (ui->filter_te.len == 0) {
            const char *ph = (ui->view == VIEW_SEARCH) ? "Search Spotify..." : "Filter...";
            cr_draw_text(&ui->ren, cr, fx + 28, ty, fw - 36, 11.5, false, th->muted, ALIGN_LEFT, ph);
        }
        te_draw(&ui->filter_te, &ui->ren, cr, fx + 22, 7, fw - 44, 28, 11.5, false, ui->filter_focused);
        if (ui->filter_te.len > 0) {
            bool hov_x = pt_in(ui->mx, ui->my, fx + fw - 22, 7, 22, 28);
            cr_draw_glyph(cr, GLYPH_CLOSE, fx + fw - 13, ty, 9.0, hov_x ? th->fg_bright : th->muted);
        }
    } else {
        double fx = search_r - 78.0;
        bool hov_f2 = pt_in(ui->mx, ui->my, fx, 7, 78, 28);
        if (hov_f2) cr_fill_rounded(cr, fx, 7, 78, 28, 6.0, th->surface_hover);
        cr_draw_text(&ui->ren, cr, search_r - 26, ty, 0, 11.5, false, hov_f2 ? th->fg_bright : th->muted, ALIGN_RIGHT,
                     ui->view == VIEW_SEARCH ? "Search" : "Filter");
        cr_draw_glyph(cr, GLYPH_SEARCH, search_r - 12, ty, 10.5, hov_f2 ? th->fg_bright : th->muted);
    }
}

static void draw_sidebar(AppUi *ui, cairo_t *cr) {
    Theme *th = &ui->ren.theme;
    double body_y = TOPBAR_H;
    double body_h = ui->lh - TOPBAR_H - PLAYER_H;
    double sb = ui->sidebar_w;

    cr_vline(cr, sb, body_y, body_y + body_h, th->border);

    struct { const char *lbl; VecGlyph g; ViewKind vk; int count; } nav[6] = {
        { "Search",      GLYPH_SEARCH, VIEW_SEARCH,  -1 },
        { "Liked Songs", GLYPH_HEART,  VIEW_LIKED,   (int)ui->liked.count },
        { "Albums",      GLYPH_DISC,   VIEW_ALBUMS,  (int)ui->albums.count },
        { "Artists",     GLYPH_USER,   VIEW_ARTISTS, (int)ui->artists.count },
        { "Queue",       GLYPH_QUEUE,  VIEW_QUEUE,   (int)ui->player.up_next_count },
        { "Recent",      GLYPH_CLOCK,  VIEW_RECENT,  -1 },
    };

    double ny = body_y + 10.0;
    for (int i = 0; i < 6; i++) {
        double ry = ny + i * 32.0;
        bool active = (ui->view == nav[i].vk) ||
                      (nav[i].vk == VIEW_ALBUMS && ui->view == VIEW_ALBUM_DETAIL) ||
                      (nav[i].vk == VIEW_ARTISTS && ui->view == VIEW_ARTIST_DETAIL);
        bool hov = (ui->overlay == OV_NONE) && pt_in(ui->mx, ui->my, 8, ry, sb - 16, 30);
        if (active || hov) cr_fill_rounded(cr, 8, ry, sb - 16, 30, 6.0, th->surface_hover);
        double cy = ry + 15.0;
        cr_draw_glyph(cr, nav[i].g, 24, cy, 11.5, active ? th->fg_bright : th->muted);
        cr_draw_text(&ui->ren, cr, 40, cy, sb - 78, 12.0, active, active ? th->fg_bright : th->fg,
                     ALIGN_LEFT, nav[i].lbl);
        if (nav[i].count > 0) {
            char nb[16];
            snprintf(nb, sizeof(nb), "%d", nav[i].count);
            cr_draw_text(&ui->ren, cr, sb - 16, cy, 0, 10.5, false, th->muted, ALIGN_RIGHT, nb);
        }
    }

    double pl_div_y = ny + 6 * 32.0 + 10.0;
    cr_hline(cr, 0, sb, pl_div_y, th->border);
    cr_draw_text(&ui->ren, cr, 16, pl_div_y + 20, 0, 11.0, false, th->muted, ALIGN_LEFT, "Playlists");

    /* + New Playlist button */
    bool hov_plus = (ui->overlay == OV_NONE) && pt_in(ui->mx, ui->my, sb - 32, pl_div_y + 8, 24, 24);
    if (hov_plus) cr_fill_rounded(cr, sb - 32, pl_div_y + 8, 24, 24, 5.0, th->surface_hover);
    cr_draw_glyph(cr, GLYPH_PLUS, sb - 20, pl_div_y + 20, 10.5, hov_plus ? th->fg_bright : th->muted);

    /* Scrollable playlist list */
    double list_top = pl_div_y + 36.0;
    double list_h = (body_y + body_h) - list_top - 6.0;
    if (list_h <= 10.0) return;

    double max_sb = (double)ui->playlists.count * 30.0 - list_h;
    if (max_sb < 0.0) max_sb = 0.0;
    if (ui->sb_scroll_y > max_sb) ui->sb_scroll_y = max_sb;
    if (ui->sb_scroll_y < 0.0) ui->sb_scroll_y = 0.0;

    cairo_save(cr);
    cairo_rectangle(cr, 0, list_top, sb, list_h);
    cairo_clip(cr);

    for (size_t i = 0; i < ui->playlists.count; i++) {
        double ry = list_top + (double)i * 30.0 - ui->sb_scroll_y;
        if (ry + 28.0 < list_top) continue;
        if (ry > list_top + list_h) break;
        const Playlist *p = &ui->playlists.items[i];
        bool active = (ui->view == VIEW_PLAYLIST && strcmp(ui->view_id, p->id) == 0);
        bool hov = (ui->overlay == OV_NONE) && pt_in(ui->mx, ui->my, 8, ry, sb - 16, 28) && ui->my >= list_top;
        if (active || hov) cr_fill_rounded(cr, 8, ry, sb - 16, 28, 6.0, th->surface_hover);

        char curi[96];
        snprintf(curi, sizeof(curi), "spotify:playlist:%s", p->id);
        bool is_playing_ctx = (ui->player.mode == PMODE_PLAYING || ui->player.mode == PMODE_LOADING) &&
                              strcmp(ui->player.context_uri, curi) == 0;
        double cy = ry + 14.0;
        if (is_playing_ctx) {
            cr_set_color(cr, th->accent);
            cairo_new_sub_path(cr);
            cairo_arc(cr, 20, cy, 3.0, 0, 2 * M_PI);
            cairo_fill(cr);
            cr_draw_text(&ui->ren, cr, 31, cy, sb - 44, 12.0, active, active ? th->fg_bright : th->fg,
                         ALIGN_LEFT, p->name);
        } else {
            cr_draw_text(&ui->ren, cr, 16, cy, sb - 30, 12.0, active, active ? th->fg_bright : th->fg,
                         ALIGN_LEFT, p->name);
        }
    }
    cairo_restore(cr);
}

/* Draws individually hoverable/clickable artist links ("2Pac, Talent") clipped to max_w. */
static double draw_artist_links(AppUi *ui, cairo_t *cr, double x, double y, double max_w, double size,
                                const char *artist, const char *artist_id,
                                const char *artist_parts, const char *artist_ids,
                                bool can_hover, double hit_top, double hit_bot, Color base_col) {
    Theme *th = &ui->ren.theme;
    ArtistRef refs[MAX_ARTIST_REFS];
    int n = split_artist_refs(artist, artist_id, artist_parts, artist_ids, refs, MAX_ARTIST_REFS);
    if (n == 0) return 0.0;

    /* Fast path: non-hovered row skips all Pango width measurements */
    if (!can_hover && n == 1) {
        cr_draw_text(&ui->ren, cr, x, y, max_w, size, false, base_col, ALIGN_LEFT, refs[0].name);
        return 0.0;
    }

    double comma_w = (n > 1) ? cr_text_width(&ui->ren, cr, size, false, ", ") : 0.0;
    double cur_x = 0.0;
    for (int i = 0; i < n; i++) {
        if (i > 0) {
            if (cur_x + comma_w >= max_w - 8.0) break;
            cr_draw_text(&ui->ren, cr, x + cur_x, y, max_w - cur_x, size, false, th->muted, ALIGN_LEFT, ", ");
            cur_x += comma_w;
        }
        double rem = max_w - cur_x;
        if (rem < 10.0) break;
        double nw = cr_text_width(&ui->ren, cr, size, false, refs[i].name);
        double sw = fmin(rem, nw);
        bool hov = can_hover && refs[i].id[0] &&
                   ui->my >= hit_top && ui->my <= hit_bot &&
                   ui->mx >= x + cur_x && ui->mx <= x + cur_x + sw;
        cr_draw_text(&ui->ren, cr, x + cur_x, y, rem, size, false,
                     hov ? th->fg_bright : base_col, ALIGN_LEFT, refs[i].name);
        cur_x += sw;
        if (nw > rem) break;
    }
    return cur_x;
}

static bool hit_artist_link(const char *artist, const char *artist_id,
                            const char *artist_parts, const char *artist_ids,
                            double x, double max_w, double size, double mx, ArtistRef *out) {
    if (mx < x || mx > x + max_w) return false;
    ArtistRef refs[MAX_ARTIST_REFS];
    int n = split_artist_refs(artist, artist_id, artist_parts, artist_ids, refs, MAX_ARTIST_REFS);
    if (n == 0) return false;
    /* JetBrainsMono exact monospace advance (0.60 * font size) */
    double ch_w = size * 0.602;
    double comma_w = 2.0 * ch_w;
    double cur_x = 0.0;
    for (int i = 0; i < n; i++) {
        if (i > 0) {
            if (cur_x + comma_w >= max_w - 8.0) break;
            cur_x += comma_w;
        }
        double rem = max_w - cur_x;
        if (rem < 10.0) break;
        double nw = (double)utf8_glyph_count(refs[i].name) * ch_w;
        double sw = fmin(rem, nw);
        if (mx >= x + cur_x && mx <= x + cur_x + sw + 1.0 && refs[i].id[0]) {
            if (out) *out = refs[i];
            return true;
        }
        cur_x += sw;
        if (nw > rem) break;
    }
    return false;
}

static void draw_track_rows(AppUi *ui, cairo_t *cr, const TrackList *tl,
                            const size_t *vis, size_t vis_n,
                            double mx, double mw, double start_y, double clip_bottom,
                            bool compact_album) {
    Theme *th = &ui->ren.theme;
    double rh = compact_album ? COMPACT_ROW_H : ROW_H;
    double c_num = mx + 26.0;
    double c_tit = mx + 52.0;
    double c_alb = mx + mw * 0.56;
    double c_hrt = mx + mw - 76.0;
    double c_dur = mx + mw - 20.0;
    int cov_px = (int)lround(28.0 * ui->scale);

    for (size_t i = 0; i < vis_n; i++) {
        double ry = start_y + (double)i * rh;
        if (ry + rh < TOPBAR_H) continue;
        if (ry > clip_bottom) break;

        const Track *t = &tl->items[vis[i]];
        double rcy = ry + rh * 0.5;
        bool is_playing = ui->player.has_track && strcmp(ui->player.current.id, t->id) == 0;
        bool hov = (ui->overlay == OV_NONE) && pt_in(ui->mx, ui->my, mx + 10, ry + 1, mw - 20, rh - 2) &&
                   ui->my >= TOPBAR_H && ui->my <= clip_bottom;
        bool sel = ((int)i == ui->sel_idx);

        if (hov || sel) cr_fill_rounded(cr, mx + 10, ry + 2, mw - 20, rh - 4, 6.0, th->surface_hover);

        /* Left index / rose playing dot / hover play */
        if (is_playing && (ui->player.mode == PMODE_PLAYING || ui->player.mode == PMODE_LOADING)) {
            cr_set_color(cr, th->accent);
            cairo_new_sub_path(cr);
            cairo_arc(cr, c_num, rcy, 3.2, 0, 2 * M_PI);
            cairo_fill(cr);
        } else if (hov) {
            cr_draw_glyph(cr, GLYPH_PLAY, c_num, rcy, 9.0, th->fg_bright);
        } else {
            char nb[24];
            snprintf(nb, sizeof(nb), "%zu", i + 1);
            cr_draw_text(&ui->ren, cr, c_num, rcy, 0, 11.0, false,
                         is_playing ? th->fg_bright : th->muted, ALIGN_CENTER, nb);
        }

        if (compact_album) {
            double tmax = c_hrt - c_tit - 18.0;
            cr_draw_text(&ui->ren, cr, c_tit, rcy, tmax, 12.5, is_playing,
                         is_playing ? th->fg_bright : th->fg, ALIGN_LEFT, t->title);
        } else {
            cairo_surface_t *cs = covers_get(ui->covers, t->cover_url, cov_px);
            cr_draw_cover(&ui->ren, cr, cs, c_tit, rcy - 14.0, 28.0, 4.0, ui->scale);
            double tx = c_tit + 38.0;
            double tmax = c_alb - tx - 14.0;
            if (tmax < 40.0) tmax = 40.0;
            cr_draw_text(&ui->ren, cr, tx, rcy - 7.5, tmax, 12.0, is_playing,
                         is_playing ? th->fg_bright : th->fg, ALIGN_LEFT, t->title);
            draw_artist_links(ui, cr, tx, rcy + 8.5, tmax, 10.5,
                              t->artist, t->artist_id, t->artist_parts, t->artist_ids,
                              hov, rcy, ry + rh, th->muted);
            double amax = c_hrt - c_alb - 16.0;
            if (amax > 30.0) {
                bool hov_alb = false;
                if (hov && t->album_id[0] && ui->mx >= c_alb && ui->mx <= c_alb + amax) {
                    double albw = fmin(amax, cr_text_width(&ui->ren, cr, 11.5, false, t->album));
                    hov_alb = (ui->mx <= c_alb + albw);
                }
                cr_draw_text(&ui->ren, cr, c_alb, rcy, amax, 11.5, false,
                             hov_alb ? th->fg_bright : th->muted, ALIGN_LEFT, t->album);
            }
        }

        /* Heart: subtle monochrome filled when liked, quiet outline only on hover when unliked */
        bool hov_hrt = hov && fabs(ui->mx - c_hrt) <= 14.0;
        if (t->liked) {
            cr_draw_glyph(cr, GLYPH_HEART_FILLED, c_hrt, rcy, 11.0,
                          hov_hrt ? th->fg_bright : (Color){ 0.631, 0.631, 0.667, 1.0 });
        } else if (hov) {
            cr_draw_glyph(cr, GLYPH_HEART, c_hrt, rcy, 11.0, hov_hrt ? th->fg_bright : th->muted);
        }

        char dbuf[16];
        fmt_ms(t->duration_ms, dbuf, sizeof(dbuf));
        cr_draw_text(&ui->ren, cr, c_dur, rcy, 0, 11.0, false, th->muted, ALIGN_RIGHT, dbuf);
    }
}

static void draw_col_header(AppUi *ui, cairo_t *cr, double mx, double mw, double y, bool compact_album) {
    Theme *th = &ui->ren.theme;
    double cy = y + COLHDR_H * 0.5;
    double c_num = mx + 26.0;
    double c_tit = mx + 52.0;
    double c_alb = mx + mw * 0.56;
    double c_dur = mx + mw - 20.0;

    cr_draw_text(&ui->ren, cr, c_num, cy, 0, 11.0, false, th->muted, ALIGN_CENTER, "#");
    cr_draw_text(&ui->ren, cr, c_tit, cy, 0, 11.0, ui->sort_col == SORT_TITLE,
                 ui->sort_col == SORT_TITLE ? th->fg_bright : th->muted, ALIGN_LEFT, "Title");
    if (ui->sort_col == SORT_TITLE)
        cr_draw_glyph(cr, ui->sort_desc ? GLYPH_CHEVRON_DOWN : GLYPH_CHEVRON_UP,
                      c_tit + 44, cy, 8.0, th->fg_bright);
    if (!compact_album) {
        cr_draw_text(&ui->ren, cr, c_alb, cy, 0, 11.0, ui->sort_col == SORT_ALBUM,
                     ui->sort_col == SORT_ALBUM ? th->fg_bright : th->muted, ALIGN_LEFT, "Album");
        if (ui->sort_col == SORT_ALBUM)
            cr_draw_glyph(cr, ui->sort_desc ? GLYPH_CHEVRON_DOWN : GLYPH_CHEVRON_UP,
                          c_alb + 44, cy, 8.0, th->fg_bright);
    }
    cr_draw_text(&ui->ren, cr, c_dur, cy, 0, 11.0, ui->sort_col == SORT_DURATION,
                 ui->sort_col == SORT_DURATION ? th->fg_bright : th->muted, ALIGN_RIGHT, "Duration");
    cr_hline(cr, mx, mx + mw, y + COLHDR_H, th->border);
}

static void draw_context_header(AppUi *ui, cairo_t *cr, double mx, double mw, double y,
                                const char *cover_url, const char *title, const char *subtitle,
                                double cover_rad, bool show_save_btn, bool saved_flag) {
    Theme *th = &ui->ren.theme;
    int cov_px = (int)lround(86.0 * ui->scale);
    cairo_surface_t *cs = covers_get(ui->covers, cover_url, cov_px);
    cr_draw_cover(&ui->ren, cr, cs, mx + 22, y + 18, 86.0, cover_rad, ui->scale);

    double hx = mx + 22 + 86 + 20;
    double max_tw = mw - (hx - mx) - 20.0;
    cr_draw_text(&ui->ren, cr, hx, y + 36, max_tw, 17.5, true, th->fg_bright, ALIGN_LEFT, title);

    if (ui->view == VIEW_ALBUM_DETAIL && ui->view_album.artist[0] && ui->view_album.artist_id[0]) {
        double aw = draw_artist_links(ui, cr, hx, y + 59, max_tw, 11.5,
                                      ui->view_album.artist, ui->view_album.artist_id,
                                      ui->view_album.artist_parts, ui->view_album.artist_ids,
                                      ui->overlay == OV_NONE, y + 48, y + 70, th->fg);
        ui->album_artist_w = aw;
        size_t alen = strlen(ui->view_album.artist);
        if (strncmp(subtitle, ui->view_album.artist, alen) == 0 && subtitle[alen]) {
            cr_draw_text(&ui->ren, cr, hx + aw, y + 59, fmax(0.0, max_tw - aw), 11.5, false,
                         th->muted, ALIGN_LEFT, subtitle + alen);
        }
    } else {
        cr_draw_text(&ui->ren, cr, hx, y + 59, max_tw, 11.5, false, th->muted, ALIGN_LEFT, subtitle);
    }

    /* Action buttons: flat monochrome Play + Shuffle (+ Save for albums) */
    double ay = y + 79.0;
    bool hov_p = (ui->overlay == OV_NONE) && pt_in(ui->mx, ui->my, hx, ay, 80, 26);
    cr_fill_rounded(cr, hx, ay, 80, 26, 6.0, hov_p ? th->border : th->surface_hover);
    cr_draw_glyph(cr, GLYPH_PLAY, hx + 18, ay + 13, 9.0, th->fg_bright);
    cr_draw_text(&ui->ren, cr, hx + 32, ay + 13, 0, 12.0, true, th->fg_bright, ALIGN_LEFT, "Play");

    bool hov_s = (ui->overlay == OV_NONE) && pt_in(ui->mx, ui->my, hx + 88, ay, 30, 26);
    if (hov_s) cr_fill_rounded(cr, hx + 88, ay, 30, 26, 6.0, th->surface_hover);
    cr_draw_glyph(cr, GLYPH_SHUFFLE, hx + 103, ay + 13, 13.0, ui->player.shuffle ? th->accent : th->fg);

    if (show_save_btn) {
        bool hov_sv = (ui->overlay == OV_NONE) && pt_in(ui->mx, ui->my, hx + 124, ay, 30, 26);
        if (hov_sv) cr_fill_rounded(cr, hx + 124, ay, 30, 26, 6.0, th->surface_hover);
        cr_draw_glyph(cr, saved_flag ? GLYPH_HEART_FILLED : GLYPH_HEART, hx + 139, ay + 13, 12.5,
                      saved_flag ? (Color){ 0.631, 0.631, 0.667, 1.0 } : th->muted);
    }

    cr_hline(cr, mx, mx + mw, y + CTX_HDR_H, th->border);
}

static void draw_album_grid(AppUi *ui, cairo_t *cr, const AlbumList *list,
                            double mx, double mw, double start_y, double clip_bottom,
                            double *out_total_h) {
    Theme *th = &ui->ren.theme;
    const char *q = (ui->view == VIEW_ALBUMS) ? ui->filter_te.buf : "";
    double pad = 18.0, gap = 14.0;
    int cols = (int)((mw - pad * 2 + gap) / (152.0 + gap));
    if (cols < 2) cols = 2;
    double tile_w = floor((mw - pad * 2 - gap * (cols - 1)) / cols);
    double cov_sz = tile_w - 16.0;
    double tile_h = cov_sz + 48.0;
    int cov_px = (int)lround(cov_sz * ui->scale);

    int vis_i = 0;
    for (size_t i = 0; i < list->count; i++) {
        const Album *a = &list->items[i];
        if (*q && !ci_contains(a->name, q) && !ci_contains(a->artist, q)) continue;
        int col = vis_i % cols;
        int row = vis_i / cols;
        vis_i++;
        double tx = mx + pad + col * (tile_w + gap);
        double ty = start_y + row * (tile_h + 10.0);
        if (ty + tile_h < TOPBAR_H) continue;
        if (ty > clip_bottom) continue;

        bool hov = (ui->overlay == OV_NONE) && pt_in(ui->mx, ui->my, tx, ty, tile_w, tile_h) &&
                   ui->my >= TOPBAR_H && ui->my <= clip_bottom;
        if (hov) cr_fill_rounded(cr, tx, ty, tile_w, tile_h, 8.0, th->surface_hover);

        cairo_surface_t *cs = covers_get(ui->covers, a->cover_url, cov_px);
        cr_draw_cover(&ui->ren, cr, cs, tx + 8, ty + 8, cov_sz, 6.0, ui->scale);
        if (hov) {
            double bx = tx + 8 + cov_sz - 28;
            double by = ty + 8 + cov_sz - 28;
            bool hov_p = pt_in(ui->mx, ui->my, bx, by, 22, 22);
            cr_fill_rounded(cr, bx, by, 22, 22, 5.0, hov_p ? th->surface_hover : th->bg);
            cr_stroke_rounded(cr, bx, by, 22, 22, 5.0, 1.0, hov_p ? th->border_strong : th->border);
            cr_draw_glyph(cr, GLYPH_PLAY, bx + 11, by + 11, 8.5, hov_p ? th->accent : th->fg_bright);
        }
        cr_draw_text(&ui->ren, cr, tx + 8, ty + 8 + cov_sz + 14, cov_sz, 11.5, hov,
                     hov ? th->fg_bright : th->fg, ALIGN_LEFT, a->name);
        cr_draw_text(&ui->ren, cr, tx + 8, ty + 8 + cov_sz + 29, cov_sz, 10.5, false,
                     th->muted, ALIGN_LEFT, a->artist);
    }
    int rows = (vis_i + cols - 1) / cols;
    if (out_total_h) *out_total_h = rows > 0 ? rows * (tile_h + 10.0) + 16.0 : 40.0;
}

static void draw_main_pane(AppUi *ui, cairo_t *cr) {
    Theme *th = &ui->ren.theme;
    double mx = ui->sidebar_w + 1.0;
    double mw = ui->lw - mx;
    double top = TOPBAR_H;
    double bot = ui->lh - PLAYER_H;
    double vh = bot - top;

    /* Auth onboarding if user has no token & no cached library */
    if (!auth_has_token(ui->auth) && ui->liked.count == 0 && ui->playlists.count == 0) {
        double cx = mx + mw * 0.5;
        double cy = top + vh * 0.45;
        cr_draw_glyph(cr, GLYPH_MUSIC_NOTE, cx, cy - 36, 28.0, th->muted);
        cr_draw_text(&ui->ren, cr, cx, cy, 0, 15.0, true, th->fg_bright, ALIGN_CENTER, "Connect Spotify");
        cr_draw_text(&ui->ren, cr, cx, cy + 24, mw - 40, 11.5, false, th->muted, ALIGN_CENTER,
                     auth_has_client_id(ui->auth)
                     ? "Authenticate once via browser OAuth2 PKCE"
                     : "Set client_id in ~/.config/wlspot/config.toml");
        if (auth_has_client_id(ui->auth)) {
            bool hov = pt_in(ui->mx, ui->my, cx - 76, cy + 44, 152, 30);
            cr_fill_rounded(cr, cx - 76, cy + 44, 152, 30, 6.0, hov ? th->border : th->surface_hover);
            cr_draw_text(&ui->ren, cr, cx, cy + 59, 0, 12.0, true, th->fg_bright, ALIGN_CENTER, "Sign in with Spotify");
        }
        return;
    }

    cairo_save(cr);
    cairo_rectangle(cr, mx, top, mw, vh);
    cairo_clip(cr);

    double total_h = 0.0;

    if (ui->view == VIEW_LIKED || ui->view == VIEW_PLAYLIST || ui->view == VIEW_RECENT ||
        ui->view == VIEW_ALBUM_DETAIL || ui->view == VIEW_RADIO) {
        const TrackList *tl = active_raw_tracks(ui);
        size_t vis_n = 0;
        size_t *vis = build_visible_indices(ui, tl, &vis_n);
        bool is_alb = (ui->view == VIEW_ALBUM_DETAIL);
        double rh = is_alb ? COMPACT_ROW_H : ROW_H;

        char dur[48], sub[384];
        fmt_total_dur(tl, dur, sizeof(dur));
        if (ui->view == VIEW_ALBUM_DETAIL) {
            char yr[8] = {0};
            if (strlen(ui->view_album.release_date) >= 4) memcpy(yr, ui->view_album.release_date, 4);
            snprintf(sub, sizeof(sub), "%s · %s%s%zu tracks · %s",
                     ui->view_album.artist, yr, yr[0] ? " · " : "", tl->count, dur);
        } else if (ui->view == VIEW_PLAYLIST) {
            int pi = find_playlist_by_id(ui, ui->view_id);
            const char *own = (pi >= 0) ? ui->playlists.items[pi].owner : ui->view_playlist.owner;
            snprintf(sub, sizeof(sub), "%zu tracks · %s%s%s",
                     tl->count, dur, *own ? " · " : "", own);
        } else if (ui->view == VIEW_RADIO) {
            if (ui->radio_loading && tl->count == 0)
                str_copy(sub, sizeof(sub), "Generating Song Radio...");
            else
                snprintf(sub, sizeof(sub), "%zu tracks · %s · Song Radio", tl->count, dur);
        } else {
            snprintf(sub, sizeof(sub), "%zu tracks · %s", tl->count, dur);
        }

        const char *cov = is_alb ? ui->view_album.cover_url
                        : (ui->view == VIEW_PLAYLIST && !ui->view_cover[0]) ? ui->view_playlist.cover_url
                        : ui->view_cover;
        const char *tit = is_alb && ui->view_album.name[0] ? ui->view_album.name : ui->view_title;
        bool show_sv = is_alb || (ui->view == VIEW_PLAYLIST && !ui->view_playlist.owned && ui->view_id[0]);
        bool sv_flag = is_alb ? ui->view_album.saved : ui->view_playlist_saved;
        double y0 = top - ui->scroll_y;
        draw_context_header(ui, cr, mx, mw, y0, cov, tit, sub, 6.0, show_sv, sv_flag);
        draw_col_header(ui, cr, mx, mw, y0 + CTX_HDR_H, is_alb);
        if (vis_n > 0) {
            draw_track_rows(ui, cr, tl, vis, vis_n, mx, mw, y0 + CTX_HDR_H + COLHDR_H + 4.0, bot, is_alb);
        } else {
            const char *empty_msg = (ui->view == VIEW_RADIO && ui->radio_loading)
                                    ? "Loading Song Radio..."
                                    : (api_is_busy(ui->api) ? "Loading..." : "No tracks");
            cr_draw_text(&ui->ren, cr, mx + mw * 0.5, y0 + CTX_HDR_H + 72, 0, 12.0, false, th->muted,
                         ALIGN_CENTER, empty_msg);
        }
        total_h = CTX_HDR_H + COLHDR_H + 16.0 + (double)vis_n * rh;
        free(vis);
    } else if (ui->view == VIEW_ALBUMS) {
        double y0 = top + 14.0 - ui->scroll_y;
        if (ui->view_grid) {
            double gh = 0;
            draw_album_grid(ui, cr, &ui->albums, mx, mw, y0, bot, &gh);
            total_h = gh + 20.0;
        } else {
            const char *q = ui->filter_te.buf;
            int cov_px = (int)lround(32.0 * ui->scale);
            int vi = 0;
            for (size_t i = 0; i < ui->albums.count; i++) {
                const Album *a = &ui->albums.items[i];
                if (*q && !ci_contains(a->name, q) && !ci_contains(a->artist, q)) continue;
                double ry = y0 + vi * 44.0;
                vi++;
                if (ry + 44.0 < top || ry > bot) continue;
                bool hov = (ui->overlay == OV_NONE) && pt_in(ui->mx, ui->my, mx + 12, ry, mw - 24, 40);
                if (hov) cr_fill_rounded(cr, mx + 12, ry, mw - 24, 40, 6.0, th->surface_hover);
                cr_draw_cover(&ui->ren, cr, covers_get(ui->covers, a->cover_url, cov_px),
                              mx + 22, ry + 4, 32, 4.0, ui->scale);
                cr_draw_text(&ui->ren, cr, mx + 66, ry + 14, mw * 0.48, 12.0, hov,
                             hov ? th->fg_bright : th->fg, ALIGN_LEFT, a->name);
                cr_draw_text(&ui->ren, cr, mx + 66, ry + 29, mw * 0.48, 10.5, false, th->muted, ALIGN_LEFT, a->artist);
                char meta[32];
                snprintf(meta, sizeof(meta), "%d tracks", a->total_tracks);
                cr_draw_text(&ui->ren, cr, mx + mw - 24, ry + 20, 0, 11.0, false, th->muted, ALIGN_RIGHT, meta);
            }
            total_h = vi * 44.0 + 28.0;
        }
    } else if (ui->view == VIEW_ARTISTS) {
        double y0 = top + 14.0 - ui->scroll_y;
        const char *q = ui->filter_te.buf;
        if (ui->view_grid) {
            double pad = 18.0, gap = 14.0;
            int cols = (int)((mw - pad * 2 + gap) / (144.0 + gap));
            if (cols < 2) cols = 2;
            double tile_w = floor((mw - pad * 2 - gap * (cols - 1)) / cols);
            double cov_sz = tile_w - 16.0;
            double tile_h = cov_sz + 36.0;
            int cov_px = (int)lround(cov_sz * ui->scale);
            int vi = 0;
            for (size_t i = 0; i < ui->artists.count; i++) {
                const Artist *a = &ui->artists.items[i];
                if (*q && !ci_contains(a->name, q)) continue;
                int col = vi % cols, row = vi / cols;
                vi++;
                double tx = mx + pad + col * (tile_w + gap);
                double ty = y0 + row * (tile_h + 10.0);
                if (ty + tile_h < top || ty > bot) continue;
                bool hov = (ui->overlay == OV_NONE) && pt_in(ui->mx, ui->my, tx, ty, tile_w, tile_h);
                if (hov) cr_fill_rounded(cr, tx, ty, tile_w, tile_h, 8.0, th->surface_hover);
                cr_draw_cover(&ui->ren, cr, covers_get(ui->covers, a->cover_url, cov_px),
                              tx + 8, ty + 8, cov_sz, cov_sz * 0.5, ui->scale);
                cr_draw_text(&ui->ren, cr, tx + tile_w * 0.5, ty + 8 + cov_sz + 15, cov_sz, 11.5, hov,
                             hov ? th->fg_bright : th->fg, ALIGN_CENTER, a->name);
            }
            int rows = (vi + cols - 1) / cols;
            total_h = rows * (tile_h + 10.0) + 28.0;
        } else {
            int cov_px = (int)lround(32.0 * ui->scale);
            int vi = 0;
            for (size_t i = 0; i < ui->artists.count; i++) {
                const Artist *a = &ui->artists.items[i];
                if (*q && !ci_contains(a->name, q)) continue;
                double ry = y0 + vi * 44.0;
                vi++;
                if (ry + 44.0 < top || ry > bot) continue;
                bool hov = (ui->overlay == OV_NONE) && pt_in(ui->mx, ui->my, mx + 12, ry, mw - 24, 40);
                if (hov) cr_fill_rounded(cr, mx + 12, ry, mw - 24, 40, 6.0, th->surface_hover);
                cr_draw_cover(&ui->ren, cr, covers_get(ui->covers, a->cover_url, cov_px),
                              mx + 22, ry + 4, 32, 16.0, ui->scale);
                cr_draw_text(&ui->ren, cr, mx + 66, ry + 20, mw - 100, 12.0, hov,
                             hov ? th->fg_bright : th->fg, ALIGN_LEFT, a->name);
            }
            total_h = vi * 44.0 + 28.0;
        }
    } else if (ui->view == VIEW_ARTIST_DETAIL) {
        double y0 = top - ui->scroll_y;
        char sub[128];
        if (!ui->artist_daemon_loaded && ui->artist_albums.count == 0 && ui->view_tracks.count == 0) {
            str_copy(sub, sizeof(sub), "Loading artist profile...");
        } else {
            snprintf(sub, sizeof(sub), "%zu releases · %zu top tracks",
                     ui->artist_albums.count, ui->view_tracks.count);
        }
        const char *tit = ui->view_artist.name[0] ? ui->view_artist.name : ui->view_title;
        draw_context_header(ui, cr, mx, mw, y0, ui->view_artist.cover_url, tit, sub, 43.0,
                            ui->view_artist.id[0] != '\0', ui->view_artist.followed);
        double cur_y = y0 + CTX_HDR_H + 14.0;
        if (ui->view_tracks.count == 0 && ui->artist_albums.count == 0) {
            cr_draw_text(&ui->ren, cr, mx + mw * 0.5, y0 + CTX_HDR_H + 72, 0, 12.0, false, th->muted,
                         ALIGN_CENTER, "Loading artist profile...");
            cur_y += 100.0;
        }
        if (ui->view_tracks.count > 0) {
            cr_draw_text(&ui->ren, cr, mx + 22, cur_y, 0, 11.5, true, th->muted, ALIGN_LEFT, "Popular");
            cur_y += 18.0;
            size_t vis_n = ui->view_tracks.count > 10 ? 10 : ui->view_tracks.count;
            size_t vis_arr[10];
            for (size_t i = 0; i < vis_n; i++) vis_arr[i] = i;
            draw_track_rows(ui, cr, &ui->view_tracks, vis_arr, vis_n, mx, mw, cur_y, bot, false);
            cur_y += vis_n * ROW_H + 18.0;
        }
        if (ui->artist_albums.count > 0) {
            cr_hline(cr, mx, mx + mw, cur_y - 6.0, th->border);
            cr_draw_text(&ui->ren, cr, mx + 22, cur_y + 12, 0, 11.5, true, th->muted, ALIGN_LEFT, "Discography");
            double gh = 0;
            draw_album_grid(ui, cr, &ui->artist_albums, mx, mw, cur_y + 28.0, bot, &gh);
            cur_y += 28.0 + gh;
        }
        total_h = (cur_y - y0) + 16.0;
    } else if (ui->view == VIEW_SEARCH) {
        double y0 = top + 14.0 - ui->scroll_y;
        double cur_y = y0;
        if (ui->filter_te.len == 0) {
            cr_draw_text(&ui->ren, cr, mx + mw * 0.5, top + vh * 0.42, 0, 12.5, false, th->muted,
                         ALIGN_CENTER, "Type to filter your library or press Enter to search Spotify");
        } else {
            char hdr[96];
            snprintf(hdr, sizeof(hdr), "Tracks  (%s)", ui->search_is_remote ? "Spotify" : "Library");
            cr_draw_text(&ui->ren, cr, mx + 22, cur_y + 6, 0, 11.5, true, th->muted, ALIGN_LEFT, hdr);
            cur_y += 22.0;
            if (ui->search_tracks.count > 0) {
                size_t *vis = malloc(ui->search_tracks.count * sizeof(size_t));
                for (size_t i = 0; i < ui->search_tracks.count; i++) vis[i] = i;
                draw_track_rows(ui, cr, &ui->search_tracks, vis, ui->search_tracks.count,
                                mx, mw, cur_y, bot, false);
                free(vis);
                cur_y += ui->search_tracks.count * ROW_H + 10.0;
                if (ui->search_is_remote && ui->search_has_more) {
                    bool hov_m = pt_in(ui->mx, ui->my, mx + 22, cur_y, 108, 26);
                    cr_fill_rounded(cr, mx + 22, cur_y, 108, 26, 6.0, hov_m ? th->border : th->surface_hover);
                    cr_draw_text(&ui->ren, cr, mx + 76, cur_y + 13, 0, 11.5, false, th->fg, ALIGN_CENTER, "Load more");
                    cur_y += 38.0;
                }
            } else {
                cr_draw_text(&ui->ren, cr, mx + 22, cur_y + 14, 0, 11.5, false, th->muted, ALIGN_LEFT,
                             api_is_busy(ui->api) ? "Searching..." : "No matching tracks");
                cur_y += 36.0;
            }
            if (ui->search_albums.count > 0) {
                cr_hline(cr, mx, mx + mw, cur_y, th->border);
                cr_draw_text(&ui->ren, cr, mx + 22, cur_y + 18, 0, 11.5, true, th->muted, ALIGN_LEFT, "Albums");
                double gh = 0;
                draw_album_grid(ui, cr, &ui->search_albums, mx, mw, cur_y + 34.0, bot, &gh);
                cur_y += 34.0 + gh;
            }
            if (ui->search_artists.count > 0) {
                cr_hline(cr, mx, mx + mw, cur_y, th->border);
                cr_draw_text(&ui->ren, cr, mx + 22, cur_y + 18, 0, 11.5, true, th->muted, ALIGN_LEFT, "Artists");
                cur_y += 32.0;
                int cov_px = (int)lround(30.0 * ui->scale);
                for (size_t i = 0; i < ui->search_artists.count; i++) {
                    const Artist *a = &ui->search_artists.items[i];
                    double ry = cur_y + i * 40.0;
                    if (ry + 40 >= top && ry <= bot) {
                        bool hov = pt_in(ui->mx, ui->my, mx + 12, ry, mw - 24, 36);
                        if (hov) cr_fill_rounded(cr, mx + 12, ry, mw - 24, 36, 6.0, th->surface_hover);
                        cr_draw_cover(&ui->ren, cr, covers_get(ui->covers, a->cover_url, cov_px),
                                      mx + 22, ry + 3, 30, 15.0, ui->scale);
                        cr_draw_text(&ui->ren, cr, mx + 64, ry + 18, mw - 96, 12.0, hov,
                                     hov ? th->fg_bright : th->fg, ALIGN_LEFT, a->name);
                    }
                }
                cur_y += ui->search_artists.count * 40.0 + 14.0;
            }
            if (ui->search_playlists.count > 0) {
                cr_hline(cr, mx, mx + mw, cur_y, th->border);
                cr_draw_text(&ui->ren, cr, mx + 22, cur_y + 18, 0, 11.5, true, th->muted, ALIGN_LEFT, "Playlists");
                cur_y += 32.0;
                int cov_px = (int)lround(30.0 * ui->scale);
                for (size_t i = 0; i < ui->search_playlists.count; i++) {
                    const Playlist *p = &ui->search_playlists.items[i];
                    double ry = cur_y + i * 40.0;
                    if (ry + 40 >= top && ry <= bot) {
                        bool hov = pt_in(ui->mx, ui->my, mx + 12, ry, mw - 24, 36);
                        if (hov) cr_fill_rounded(cr, mx + 12, ry, mw - 24, 36, 6.0, th->surface_hover);
                        cr_draw_cover(&ui->ren, cr, covers_get(ui->covers, p->cover_url, cov_px),
                                      mx + 22, ry + 3, 30, 4.0, ui->scale);
                        cr_draw_text(&ui->ren, cr, mx + 64, ry + 18, mw - 160, 12.0, hov,
                                     hov ? th->fg_bright : th->fg, ALIGN_LEFT, p->name);
                        cr_draw_text(&ui->ren, cr, mx + mw - 24, ry + 18, 0, 11.0, false, th->muted, ALIGN_RIGHT, p->owner);
                    }
                }
                cur_y += ui->search_playlists.count * 40.0 + 14.0;
            }
        }
        total_h = (cur_y - y0) + 24.0;
    } else if (ui->view == VIEW_QUEUE) {
        double y0 = top + 14.0 - ui->scroll_y;
        double cur_y = y0;
        int cov_px = (int)lround(28.0 * ui->scale);

        cr_draw_text(&ui->ren, cr, mx + 22, cur_y + 8, 0, 11.0, false, th->muted, ALIGN_LEFT, "Now Playing");
        if (ui->player.user_queue_len > 0) {
            const char *cl = ui->confirm_clear_queue ? "Confirm clear?" : "Clear added";
            bool hov_c = pt_in(ui->mx, ui->my, mx + mw - 120, cur_y - 4, 102, 24);
            if (hov_c || ui->confirm_clear_queue)
                cr_fill_rounded(cr, mx + mw - 120, cur_y - 4, 102, 24, 5.0, th->surface_hover);
            cr_draw_text(&ui->ren, cr, mx + mw - 22, cur_y + 8, 0, 11.0, ui->confirm_clear_queue,
                         ui->confirm_clear_queue ? th->danger : th->muted, ALIGN_RIGHT, cl);
        }
        cur_y += 24.0;

        if (ui->player.has_track) {
            bool no_ov = (ui->overlay == OV_NONE);
            double tmax = fmax(80.0, mw - 180.0);
            double tw = fmin(tmax, cr_text_width(&ui->ren, cr, 12.0, true, ui->player.current.title));
            ui->queue_np_title_w = tw;
            bool hov_nt = no_ov && ui->player.current.album_id[0] &&
                          pt_in(ui->mx, ui->my, mx + 84, cur_y + 4, tw, 18);

            cr_set_color(cr, th->accent);
            cairo_new_sub_path(cr);
            cairo_arc(cr, mx + 26, cur_y + 21, 3.2, 0, 2 * M_PI);
            cairo_fill(cr);
            cr_draw_cover(&ui->ren, cr, covers_get(ui->covers, ui->player.current.cover_url, cov_px),
                          mx + 44, cur_y + 7, 28, 4.0, ui->scale);
            cr_draw_text(&ui->ren, cr, mx + 84, cur_y + 13, tmax, 12.0, true, th->fg_bright,
                         ALIGN_LEFT, ui->player.current.title);
            if (hov_nt) cr_hline(cr, mx + 84, mx + 84 + tw, cur_y + 21, th->fg_bright);
            draw_artist_links(ui, cr, mx + 84, cur_y + 29, tmax, 10.5,
                              ui->player.current.artist, ui->player.current.artist_id,
                              ui->player.current.artist_parts, ui->player.current.artist_ids,
                              no_ov, cur_y + 21, cur_y + 42, th->muted);
            char db[16]; fmt_ms(ui->player.current.duration_ms, db, sizeof(db));
            cr_draw_text(&ui->ren, cr, mx + mw - 22, cur_y + 21, 0, 11.0, false, th->muted, ALIGN_RIGHT, db);
            cur_y += 48.0;
        } else {
            ui->queue_np_title_w = 0.0;
            cr_draw_text(&ui->ren, cr, mx + 22, cur_y + 18, 0, 12.0, false, th->muted, ALIGN_LEFT, "Nothing playing");
            cur_y += 40.0;
        }

        cr_hline(cr, mx, mx + mw, cur_y, th->border);
        cur_y += 14.0;
        cr_draw_text(&ui->ren, cr, mx + 22, cur_y + 6, 0, 11.0, false, th->muted, ALIGN_LEFT, "Up Next");
        cur_y += 22.0;

        for (size_t i = 0; i < ui->player.up_next_count; i++) {
            double ry = cur_y + i * ROW_H;
            if (ry + ROW_H >= top && ry <= bot) {
                const QueueItem *qi = &ui->player.up_next[i];
                bool hov = (ui->overlay == OV_NONE) && pt_in(ui->mx, ui->my, mx + 10, ry + 2, mw - 20, ROW_H - 4);
                if (hov) cr_fill_rounded(cr, mx + 10, ry + 2, mw - 20, ROW_H - 4, 6.0, th->surface_hover);
                double rcy = ry + ROW_H * 0.5;
                if (hov) cr_draw_glyph(cr, GLYPH_PLAY, mx + 26, rcy, 9.0, th->fg_bright);
                else {
                    char nb[24]; snprintf(nb, sizeof(nb), "%zu", i + 1);
                    cr_draw_text(&ui->ren, cr, mx + 26, rcy, 0, 11.0, false,
                                 qi->from_user ? th->fg : th->muted, ALIGN_CENTER, nb);
                }
                cr_draw_cover(&ui->ren, cr, covers_get(ui->covers, qi->track.cover_url, cov_px),
                              mx + 44, rcy - 14, 28, 4.0, ui->scale);
                cr_draw_text(&ui->ren, cr, mx + 84, rcy - 7.5, mw - 180, 12.0, false,
                             hov ? th->fg_bright : th->fg, ALIGN_LEFT, qi->track.title);
                cr_draw_text(&ui->ren, cr, mx + 84, rcy + 8.5, mw - 180, 10.5, false, th->muted,
                             ALIGN_LEFT, qi->track.artist);
                if (hov) {
                    bool hx = fabs(ui->mx - (mx + mw - 26)) <= 12.0;
                    cr_draw_glyph(cr, GLYPH_CLOSE, mx + mw - 26, rcy, 9.5, hx ? th->fg_bright : th->muted);
                } else {
                    char db[16]; fmt_ms(qi->track.duration_ms, db, sizeof(db));
                    cr_draw_text(&ui->ren, cr, mx + mw - 22, rcy, 0, 11.0, false, th->muted, ALIGN_RIGHT, db);
                }
            }
        }
        total_h = (cur_y - y0) + ui->player.up_next_count * ROW_H + 24.0;
    } else if (ui->view == VIEW_LYRICS) {
        /* Sticky compact header for currently playing track + sync status */
        double hdr_y = top;
        double body_top = top + LYRICS_HDR_H;
        double body_h = bot - body_top;

        if (!ui->player.has_track) {
            cr_draw_text(&ui->ren, cr, mx + mw * 0.5, top + vh * 0.45, 0, 13.0, false, th->muted,
                         ALIGN_CENTER, "Play a song to follow synced lyrics");
            total_h = vh;
        } else {
            int cov_px = (int)lround(46.0 * ui->scale);
            cr_draw_cover(&ui->ren, cr, covers_get(ui->covers, ui->player.current.cover_url, cov_px),
                          mx + 22.0, hdr_y + 14.0, 46.0, 6.0, ui->scale);
            double hx = mx + 82.0;
            double right_w = (ui->lyrics.synced && ui->lyrics_user_scrolled) ? 210.0 : 145.0;
            double tmax = fmax(80.0, mw - (hx - mx) - right_w);
            double tw = fmin(tmax, cr_text_width(&ui->ren, cr, 14.0, true, ui->player.current.title));
            ui->lyrics_hdr_title_w = tw;
            bool hov_ht = (ui->overlay == OV_NONE) && ui->player.current.album_id[0] &&
                          pt_in(ui->mx, ui->my, hx, hdr_y + 14.0, tw, 22.0);
            cr_draw_text(&ui->ren, cr, hx, hdr_y + 26.0, tmax, 14.0, true, th->fg_bright,
                         ALIGN_LEFT, ui->player.current.title);
            if (hov_ht) cr_hline(cr, hx, hx + tw, hdr_y + 35.0, th->fg_bright);
            draw_artist_links(ui, cr, hx, hdr_y + 47.0, tmax, 11.5,
                              ui->player.current.artist, ui->player.current.artist_id,
                              ui->player.current.artist_parts, ui->player.current.artist_ids,
                              ui->overlay == OV_NONE, hdr_y + 37.0, hdr_y + 58.0, th->muted);

            double rx = mx + mw - 22.0;
            if (ui->lyrics.synced && ui->lyrics_user_scrolled) {
                bool hov_sy = (ui->overlay == OV_NONE) && pt_in(ui->mx, ui->my, rx - 58.0, hdr_y + 24.0, 58.0, 26.0);
                cr_fill_rounded(cr, rx - 58.0, hdr_y + 24.0, 58.0, 26.0, 6.0,
                                hov_sy ? th->border : th->surface_hover);
                cr_draw_text(&ui->ren, cr, rx - 29.0, hdr_y + 37.0, 0, 11.0, true, th->fg_bright,
                             ALIGN_CENTER, "Follow");
                rx -= 68.0;
            }
            if (ui->lyrics.source[0] && strcmp(ui->lyrics.source, "none") != 0) {
                char sbuf[64];
                snprintf(sbuf, sizeof(sbuf), "%s · %s",
                         ui->lyrics.synced ? "Synced" : "Unsynced", ui->lyrics.source);
                cr_draw_text(&ui->ren, cr, rx, hdr_y + 37.0, 0, 10.5, false, th->muted, ALIGN_RIGHT, sbuf);
            }
            cr_hline(cr, mx, mx + mw, body_top, th->border);

            /* Scrolling lyrics body clipped beneath sticky header */
            cairo_save(cr);
            cairo_rectangle(cr, mx, body_top + 1.0, mw, body_h - 1.0);
            cairo_clip(cr);

            if (ui->lyrics_loading) {
                cr_draw_text(&ui->ren, cr, mx + mw * 0.5, body_top + body_h * 0.42, 0, 12.5, false,
                             th->muted, ALIGN_CENTER, "Loading lyrics...");
                total_h = vh;
            } else if (ui->lyrics.instrumental) {
                cr_draw_text(&ui->ren, cr, mx + mw * 0.5, body_top + body_h * 0.42, 0, 13.0, false,
                             th->muted, ALIGN_CENTER, "Instrumental track");
                total_h = vh;
            } else if (ui->lyrics.count == 0) {
                cr_draw_text(&ui->ren, cr, mx + mw * 0.5, body_top + body_h * 0.42, 0, 12.5, false,
                             th->muted, ALIGN_CENTER, "No lyrics available for this track");
                total_h = vh;
            } else {
                double col_w = fmin(mw - 104.0, 620.0);
                if (col_w < 200.0) col_w = fmax(120.0, mw - 48.0);
                double col_x = mx + floor((mw - col_w) * 0.5);
                ui->lyrics_col_x = col_x;
                ui->lyrics_col_w = col_w;

                if (ui->lyrics.count > ui->lyrics_layout_cap) {
                    size_t ncap = ui->lyrics.count + 32;
                    double *ny = realloc(ui->lyrics_line_y, ncap * sizeof(double));
                    double *nh = realloc(ui->lyrics_line_h, ncap * sizeof(double));
                    if (ny && nh) {
                        ui->lyrics_line_y = ny;
                        ui->lyrics_line_h = nh;
                        ui->lyrics_layout_cap = ncap;
                    }
                }

                int act = lyrics_active_index(ui);
                double pad_top = ui->lyrics.synced ? floor(body_h * 0.24) : 28.0;
                double pad_bot = ui->lyrics.synced ? floor(body_h * 0.46) : 44.0;

                /* Cached Pass 1: re-measure Pango line heights ONLY when track, width, or active line changes */
                bool layout_dirty = (strcmp(ui->lyrics_layout_tid, ui->lyrics_track_id) != 0) ||
                                    (fabs(ui->lyrics_layout_col_w - col_w) > 0.5) ||
                                    (fabs(ui->lyrics_layout_pad_top - pad_top) > 0.5) ||
                                    (ui->lyrics_layout_act != act) ||
                                    (ui->lyrics_layout_cnt != ui->lyrics.count) ||
                                    (ui->lyrics_layout_synced != ui->lyrics.synced);
                if (layout_dirty) {
                    double cy = pad_top;
                    for (size_t i = 0; i < ui->lyrics.count; i++) {
                        const char *txt = ui->lyrics.lines[i].text;
                        bool is_act = (ui->lyrics.synced && (int)i == act);
                        double lh;
                        if (!txt[0]) {
                            lh = is_act ? 20.0 : 8.0;
                        } else {
                            double fsz = ui->lyrics.synced ? (is_act ? 17.5 : 16.5) : 14.5;
                            lh = cr_measure_wrapped(&ui->ren, cr, col_w, fsz, is_act, txt);
                        }
                        if (i < ui->lyrics_layout_cap) {
                            ui->lyrics_line_y[i] = cy;
                            ui->lyrics_line_h[i] = lh;
                        }
                        cy += lh + (txt[0] ? 16.0 : 8.0);
                    }
                    str_copy(ui->lyrics_layout_tid, sizeof(ui->lyrics_layout_tid), ui->lyrics_track_id);
                    ui->lyrics_layout_col_w = col_w;
                    ui->lyrics_layout_pad_top = pad_top;
                    ui->lyrics_layout_act = act;
                    ui->lyrics_layout_cnt = ui->lyrics.count;
                    ui->lyrics_layout_synced = ui->lyrics.synced;
                    ui->lyrics_layout_content_h = cy + pad_bot;
                }
                double content_h = ui->lyrics_layout_content_h;
                double max_sc = fmax(0.0, content_h - body_h);

                if (ui->lyrics.synced && act >= 0 && act != ui->lyrics_last_active &&
                    !ui->lyrics_user_scrolled && (size_t)act < ui->lyrics_layout_cap) {
                    ui->lyrics_last_active = act;
                    double desired = ui->lyrics_line_y[act] - body_h * 0.34;
                    if (desired < 0.0) desired = 0.0;
                    if (desired > max_sc) desired = max_sc;
                    ui->target_scroll_y = desired;
                    if (fabs(ui->target_scroll_y - ui->scroll_y) > 0.5 && ui->win) {
                        wl_win_set_animating(ui->win, true);
                    }
                }
                if (ui->scroll_y > max_sc) ui->scroll_y = max_sc;
                if (ui->target_scroll_y > max_sc) ui->target_scroll_y = max_sc;

                /* Pass 2: draw visible lines with passed-dim / current-highlight / upcoming-calm grammar */
                Color col_passed   = (Color){ 0.310, 0.310, 0.353, 1.0 }; /* #4f4f5a dimmed passed */
                Color col_upcoming = (Color){ 0.631, 0.631, 0.675, 1.0 }; /* #a1a1ac upcoming */
                for (size_t i = 0; i < ui->lyrics.count && i < ui->lyrics_layout_cap; i++) {
                    double ly = body_top + ui->lyrics_line_y[i] - ui->scroll_y;
                    double lh = ui->lyrics_line_h[i];
                    if (ly + lh < body_top) continue;
                    if (ly > bot) break;

                    const char *txt = ui->lyrics.lines[i].text;
                    bool is_act = (ui->lyrics.synced && (int)i == act);
                    bool is_passed = (ui->lyrics.synced && act >= 0 && (int)i < act);
                    bool hov = (ui->overlay == OV_NONE) && ui->lyrics.synced && txt[0] &&
                               ui->my > body_top && ui->my < bot &&
                               pt_in(ui->mx, ui->my, col_x - 10.0, ly - 5.0, col_w + 20.0, lh + 10.0);

                    if (!txt[0]) {
                        if (is_act) {
                            cr_draw_text(&ui->ren, cr, col_x, ly + 10.0, col_w, 14.0, true,
                                         th->accent, ALIGN_LEFT, "· · ·");
                        }
                        continue;
                    }

                    if (hov && !is_act) {
                        cr_fill_rounded(cr, col_x - 10.0, ly - 5.0, col_w + 20.0, lh + 10.0, 6.0, th->surface_hover);
                    }

                    if (is_act) {
                        /* Subtle Void Rose active-line dot on left margin */
                        cr_set_color(cr, th->accent);
                        cairo_new_sub_path(cr);
                        cairo_arc(cr, col_x - 16.0, ly + 11.5, 3.2, 0, 2 * M_PI);
                        cairo_fill(cr);
                    }

                    Color lc = !ui->lyrics.synced ? th->fg
                             : is_act            ? th->fg_bright
                             : hov               ? th->fg
                             : is_passed         ? col_passed
                             : col_upcoming;
                    double fsz = ui->lyrics.synced ? (is_act ? 17.5 : 16.5) : 14.5;
                    cr_draw_wrapped(&ui->ren, cr, col_x, ly, col_w, fsz, is_act, lc, txt);
                }

                total_h = LYRICS_HDR_H + content_h;
            }
            cairo_restore(cr);
        }
    }

    ui->max_scroll_y = total_h - vh;
    if (ui->max_scroll_y < 0.0) ui->max_scroll_y = 0.0;
    if (ui->scroll_y > ui->max_scroll_y) ui->scroll_y = ui->max_scroll_y;
    if (ui->target_scroll_y > ui->max_scroll_y) ui->target_scroll_y = ui->max_scroll_y;

    /* Minimal hairline scrollbar (only when scrollable) */
    if (ui->max_scroll_y > 1.0 && total_h > vh) {
        double sb_top = (ui->view == VIEW_LYRICS) ? (top + LYRICS_HDR_H + 6.0) : (top + 6.0);
        double sb_span = bot - sb_top - 6.0;
        double sb_h = fmax(28.0, (vh / total_h) * sb_span);
        double sb_y = sb_top + (ui->scroll_y / ui->max_scroll_y) * (sb_span - sb_h);
        cr_fill_rounded(cr, ui->lw - 6.0, sb_y, 3.0, sb_h, 1.5, th->border_strong);
    }

    cairo_restore(cr);
}

static void draw_player_bar(AppUi *ui, cairo_t *cr) {
    Theme *th = &ui->ren.theme;
    double pby = ui->lh - PLAYER_H;
    double pcy = pby + PLAYER_H * 0.5;
    cr_hline(cr, 0, ui->lw, pby, th->border);

    /* Left: Cover + Title / Artist + dynamically anchored Heart */
    double left_max = ui->lw * 0.28;
    if (ui->player.has_track) {
        int cov_px = (int)lround(44.0 * ui->scale);
        cr_draw_cover(&ui->ren, cr, covers_get(ui->covers, ui->player.current.cover_url, cov_px),
                      16.0, pcy - 22.0, 44.0, 6.0, ui->scale);
        double tmax = left_max - 104.0;
        if (tmax < 60.0) tmax = 60.0;
        double tw = cr_text_width(&ui->ren, cr, 12.0, true, ui->player.current.title);
        double aw_raw = cr_text_width(&ui->ren, cr, 11.0, false, ui->player.current.artist);
        double cw = fmin(tmax, fmax(tw, aw_raw));
        double hx = 72.0 + cw + 18.0;
        ui->player_heart_x = hx;
        ui->player_title_w = fmin(tmax, tw);

        bool hov_tit = (ui->overlay == OV_NONE) && ui->player.current.album_id[0] &&
                       pt_in(ui->mx, ui->my, 72.0, pcy - 20.0, ui->player_title_w, 20.0);
        cr_draw_text(&ui->ren, cr, 72.0, pcy - 8.5, tmax, 12.0, true, th->fg_bright,
                     ALIGN_LEFT, ui->player.current.title);
        if (hov_tit) cr_hline(cr, 72.0, 72.0 + ui->player_title_w, pcy - 0.5, th->fg_bright);

        ui->player_artist_w = draw_artist_links(ui, cr, 72.0, pcy + 8.5, tmax, 11.0,
                                                ui->player.current.artist, ui->player.current.artist_id,
                                                ui->player.current.artist_parts, ui->player.current.artist_ids,
                                                ui->overlay == OV_NONE, pcy, pby + PLAYER_H, th->muted);

        bool hov_h = (ui->overlay == OV_NONE) && pt_in(ui->mx, ui->my, hx - 12, pcy - 12, 24, 24);
        if (hov_h) cr_fill_rounded(cr, hx - 12, pcy - 12, 24, 24, 5.0, th->surface_hover);
        cr_draw_glyph(cr, ui->player.current.liked ? GLYPH_HEART_FILLED : GLYPH_HEART,
                      hx, pcy, 12.0,
                      ui->player.current.liked
                          ? (hov_h ? th->fg_bright : (Color){ 0.631, 0.631, 0.667, 1.0 })
                          : (hov_h ? th->fg_bright : th->muted));
    } else {
        ui->player_heart_x = 0.0;
        ui->player_title_w = 0.0;
        ui->player_artist_w = 0.0;
        cr_draw_cover(&ui->ren, cr, NULL, 16.0, pcy - 22.0, 44.0, 6.0, ui->scale);
        cr_draw_text(&ui->ren, cr, 72.0, pcy, 160, 12.0, false, th->muted, ALIGN_LEFT, "Not playing");
    }

    /* Center: Bare transport glyphs over 2px monochrome hairline timeline (Unified v4 grammar) */
    double cx = ui->lw * 0.50;
    double tr_y = pby + 23.0;
    bool playing = (ui->player.mode == PMODE_PLAYING || ui->player.mode == PMODE_LOADING);
    bool no_ov = (ui->overlay == OV_NONE);

    bool hov_sh = no_ov && pt_in(ui->mx, ui->my, cx - 84, tr_y - 12, 24, 24);
    bool hov_pr = no_ov && ui->player.can_prev && pt_in(ui->mx, ui->my, cx - 48, tr_y - 12, 24, 24);
    bool hov_pl = no_ov && pt_in(ui->mx, ui->my, cx - 14, tr_y - 13, 28, 26);
    bool hov_nx = no_ov && ui->player.can_next && pt_in(ui->mx, ui->my, cx + 24, tr_y - 12, 24, 24);
    bool hov_rp = no_ov && pt_in(ui->mx, ui->my, cx + 60, tr_y - 12, 24, 24);

    if (hov_sh) cr_fill_rounded(cr, cx - 84, tr_y - 12, 24, 24, 5.0, th->surface_hover);
    if (hov_pr) cr_fill_rounded(cr, cx - 48, tr_y - 12, 24, 24, 5.0, th->surface_hover);
    if (hov_pl) cr_fill_rounded(cr, cx - 14, tr_y - 13, 28, 26, 6.0, th->surface_hover);
    if (hov_nx) cr_fill_rounded(cr, cx + 24, tr_y - 12, 24, 24, 5.0, th->surface_hover);
    if (hov_rp) cr_fill_rounded(cr, cx + 60, tr_y - 12, 24, 24, 5.0, th->surface_hover);

    cr_draw_glyph(cr, GLYPH_SHUFFLE, cx - 72, tr_y, 12.5,
                  ui->player.shuffle ? th->accent : (hov_sh ? th->fg_bright : th->muted));
    cr_draw_glyph(cr, GLYPH_PREV, cx - 36, tr_y, 11.0,
                  ui->player.can_prev ? (hov_pr ? th->fg_bright : th->fg) : th->dim);
    cr_draw_glyph(cr, playing ? GLYPH_PAUSE : GLYPH_PLAY, cx, tr_y, 13.5,
                  playing ? th->accent : th->fg_bright);
    cr_draw_glyph(cr, GLYPH_NEXT, cx + 36, tr_y, 11.0,
                  ui->player.can_next ? (hov_nx ? th->fg_bright : th->fg) : th->dim);
    VecGlyph rg = (ui->player.repeat == REP_TRACK) ? GLYPH_REPEAT_ONE : GLYPH_REPEAT;
    cr_draw_glyph(cr, rg, cx + 72, tr_y, 12.5,
                  ui->player.repeat != REP_OFF ? th->accent : (hov_rp ? th->fg_bright : th->muted));

    double tl_w = fmin(360.0, fmax(160.0, ui->lw * 0.34));
    double tl_x = cx - tl_w * 0.5;
    double tl_y = pby + 48.0;
    uint32_t dur_ms = ui->player.has_track ? ui->player.current.duration_ms : 0;
    uint32_t pos_ms = ui->dragging_seek ? (uint32_t)(ui->drag_seek_frac * dur_ms)
                                        : player_state_live_pos_ms(&ui->player);
    double frac = (dur_ms > 0) ? fmin(1.0, (double)pos_ms / (double)dur_ms) : 0.0;

    char pbuf[16], dbuf[16];
    fmt_ms(pos_ms, pbuf, sizeof(pbuf));
    fmt_ms(dur_ms, dbuf, sizeof(dbuf));
    cr_draw_text(&ui->ren, cr, tl_x - 10, tl_y, 0, 10.5, false, th->muted, ALIGN_RIGHT, pbuf);
    cr_draw_text(&ui->ren, cr, tl_x + tl_w + 10, tl_y, 0, 10.5, false, th->muted, ALIGN_LEFT, dbuf);

    bool active_tl = ui->hover_seek || ui->dragging_seek;
    double thk = active_tl ? 3.0 : 2.0;
    cr_fill_rounded(cr, tl_x, tl_y - thk * 0.5, tl_w, thk, thk * 0.5, th->border);
    if (frac > 0.0) cr_fill_rounded(cr, tl_x, tl_y - thk * 0.5, tl_w * frac, thk, thk * 0.5, th->fg_bright);
    if (active_tl && dur_ms > 0) {
        cr_set_color(cr, th->fg_bright);
        cairo_new_sub_path(cr);
        cairo_arc(cr, tl_x + tl_w * frac, tl_y, 4.5, 0, 2 * M_PI);
        cairo_fill(cr);
    }

    /* Right: Queue toggle + Speaker + 4px rose volume slider */
    double vr_x = ui->lw - 18.0;
    double sl_w = 96.0;
    double sl_x = vr_x - sl_w;
    double vf = (double)ui->player.volume / 100.0;

    cr_fill_rounded(cr, sl_x, pcy - 2.0, sl_w, 4.0, 2.0, th->border);
    if (vf > 0.0) cr_fill_rounded(cr, sl_x, pcy - 2.0, sl_w * vf, 4.0, 2.0, th->accent);
    cr_set_color(cr, th->fg_bright);
    cairo_new_sub_path(cr);
    cairo_arc(cr, sl_x + sl_w * vf, pcy, 4.8, 0, 2 * M_PI);
    cairo_fill(cr);

    if (ui->hover_vol || ui->dragging_vol) {
        char vb[8];
        snprintf(vb, sizeof(vb), "%u%%", (unsigned)ui->player.volume);
        cr_draw_text(&ui->ren, cr, vr_x, pcy - 15.0, 0, 10.0, false, th->muted, ALIGN_RIGHT, vb);
    }

    bool hov_spk = no_ov && pt_in(ui->mx, ui->my, sl_x - 30, pcy - 13, 24, 26);
    if (hov_spk) cr_fill_rounded(cr, sl_x - 30, pcy - 13, 24, 26, 5.0, th->surface_hover);
    cr_draw_glyph(cr, ui->player.volume == 0 ? GLYPH_MUTE : GLYPH_SPEAKER,
                  sl_x - 18.0, pcy, 12.5, hov_spk ? th->fg_bright : th->fg);

    bool q_act = (ui->view == VIEW_QUEUE);
    bool hov_q = no_ov && pt_in(ui->mx, ui->my, sl_x - 58, pcy - 13, 26, 26);
    if (q_act || hov_q)
        cr_fill_rounded(cr, sl_x - 58, pcy - 13, 26, 26, 5.0, th->surface_hover);
    cr_draw_glyph(cr, GLYPH_QUEUE, sl_x - 45, pcy, 12.0, (q_act || hov_q) ? th->fg_bright : th->muted);

    bool lyr_act = (ui->view == VIEW_LYRICS);
    bool lyr_has = ui->player.has_track && !ui->lyrics_loading && ui->lyrics.count > 0 && !ui->lyrics.instrumental;
    bool lyr_avail = lyrics_btn_available(ui);
    bool hov_lyr = no_ov && lyr_avail && pt_in(ui->mx, ui->my, sl_x - 88, pcy - 13, 26, 26);
    if (lyr_act || hov_lyr)
        cr_fill_rounded(cr, sl_x - 88, pcy - 13, 26, 26, 5.0, th->surface_hover);
    Color lyr_col = lyr_act ? th->accent
                  : lyr_has ? (hov_lyr ? th->fg_bright : th->fg)
                  : (ui->player.has_track && ui->lyrics_loading) ? th->muted
                  : th->dim;
    cr_draw_glyph(cr, GLYPH_LYRICS, sl_x - 75, pcy, 12.5, lyr_col);
}

static void draw_overlays(AppUi *ui, cairo_t *cr) {
    Theme *th = &ui->ren.theme;

    if (ui->overlay == OV_TRACK_MENU) {
        double mw = 216.0;
        double mh = 12.0;
        for (int i = 0; i < ui->menu_count; i++) mh += 28.0 + (ui->menu_items[i].sep ? 9.0 : 0.0);
        cr_fill_rounded(cr, ui->menu_x, ui->menu_y, mw, mh, 10.0, th->surface);
        cr_stroke_rounded(cr, ui->menu_x, ui->menu_y, mw, mh, 10.0, 1.0, th->border);

        double my = ui->menu_y + 6.0;
        double sub_y = ui->menu_y;
        for (int i = 0; i < ui->menu_count; i++) {
            CtxItem *it = &ui->menu_items[i];
            if ((ui->menu_sub_kind == SUB_PLAYLIST && it->act == MACT_ADD_PL_SUB) ||
                (ui->menu_sub_kind == SUB_ARTIST && it->act == MACT_GO_ARTIST_SUB))
                sub_y = my;
            bool hov = (i == ui->menu_hover);
            if (hov) cr_fill_rounded(cr, ui->menu_x + 5, my, mw - 10, 26, 5.0, th->surface_hover);
            Color tc = it->danger ? th->danger : (hov ? th->fg_bright : th->fg);
            cr_draw_text(&ui->ren, cr, ui->menu_x + 14, my + 13, mw - 42, 11.5, false, tc, ALIGN_LEFT, it->label);
            if (it->has_sub)
                cr_draw_glyph(cr, GLYPH_CHEVRON_RIGHT, ui->menu_x + mw - 15, my + 13, 8.5, th->muted);
            else if (it->hint[0])
                cr_draw_text(&ui->ren, cr, ui->menu_x + mw - 14, my + 13, 0, 10.5, false, th->muted, ALIGN_RIGHT, it->hint);
            my += 28.0;
            if (it->sep) {
                cr_hline(cr, ui->menu_x + 1, ui->menu_x + mw - 1, my + 4.0, th->border);
                my += 9.0;
            }
        }

        /* Cascading submenu (scrollable Add to Playlist or multi-artist Go to Artist) */
        if (ui->menu_sub_kind == SUB_PLAYLIST) {
            int total_owned = 0;
            for (size_t i = 0; i < ui->playlists.count; i++)
                if (ui->playlists.items[i].owned) total_owned++;
            int vis_n = total_owned > 12 ? 12 : total_owned;
            int max_sc = total_owned > vis_n ? (total_owned - vis_n) : 0;
            if (ui->menu_sub_scroll > max_sc) ui->menu_sub_scroll = max_sc;
            if (ui->menu_sub_scroll < 0) ui->menu_sub_scroll = 0;

            double sw = 204.0;
            double sh = 12.0 + (vis_n > 0 ? vis_n : 1) * 28.0;
            double sx = ui->menu_x + mw + 4.0;
            if (sx + sw > ui->lw - 8.0) sx = ui->menu_x - sw - 4.0;
            double sy = sub_y - 6.0;
            if (sy + sh > ui->lh - PLAYER_H - 8.0) sy = ui->lh - PLAYER_H - sh - 8.0;
            if (sy < TOPBAR_H + 6.0) sy = TOPBAR_H + 6.0;

            cr_fill_rounded(cr, sx, sy, sw, sh, 10.0, th->surface);
            cr_stroke_rounded(cr, sx, sy, sw, sh, 10.0, 1.0, th->border);
            if (total_owned == 0) {
                cr_draw_text(&ui->ren, cr, sx + 14, sy + 20, sw - 28, 11.5, false, th->muted,
                             ALIGN_LEFT, "No editable playlists");
            } else {
                int own_i = 0, vis_i = 0;
                for (size_t i = 0; i < ui->playlists.count && vis_i < vis_n; i++) {
                    if (!ui->playlists.items[i].owned) continue;
                    if (own_i < ui->menu_sub_scroll) { own_i++; continue; }
                    double ry = sy + 6.0 + vis_i * 28.0;
                    bool h = (vis_i == ui->menu_sub_hover);
                    if (h) cr_fill_rounded(cr, sx + 5, ry, sw - (max_sc > 0 ? 15 : 10), 26, 5.0, th->surface_hover);
                    cr_draw_text(&ui->ren, cr, sx + 14, ry + 13, sw - (max_sc > 0 ? 32 : 28), 11.5, false,
                                 h ? th->fg_bright : th->fg, ALIGN_LEFT, ui->playlists.items[i].name);
                    own_i++;
                    vis_i++;
                }
                if (max_sc > 0) {
                    double sb_span = sh - 16.0;
                    double sb_h = fmax(22.0, ((double)vis_n / (double)total_owned) * sb_span);
                    double sb_y = sy + 8.0 + ((double)ui->menu_sub_scroll / (double)max_sc) * (sb_span - sb_h);
                    cr_fill_rounded(cr, sx + sw - 6.0, sb_y, 3.0, sb_h, 1.5, th->border_strong);
                }
            }
        } else if (ui->menu_sub_kind == SUB_ARTIST) {
            ArtistRef arefs[MAX_ARTIST_REFS];
            int an = split_artist_refs(ui->menu_track.artist, ui->menu_track.artist_id,
                                       ui->menu_track.artist_parts, ui->menu_track.artist_ids,
                                       arefs, MAX_ARTIST_REFS);
            double sw = 196.0;
            double sh = 12.0 + (an > 0 ? an : 1) * 28.0;
            double sx = ui->menu_x + mw + 4.0;
            if (sx + sw > ui->lw - 8.0) sx = ui->menu_x - sw - 4.0;
            double sy = sub_y - 6.0;
            if (sy + sh > ui->lh - PLAYER_H - 8.0) sy = ui->lh - PLAYER_H - sh - 8.0;
            if (sy < TOPBAR_H + 6.0) sy = TOPBAR_H + 6.0;

            cr_fill_rounded(cr, sx, sy, sw, sh, 10.0, th->surface);
            cr_stroke_rounded(cr, sx, sy, sw, sh, 10.0, 1.0, th->border);
            for (int idx = 0; idx < an; idx++) {
                double ry = sy + 6.0 + idx * 28.0;
                bool h = (idx == ui->menu_sub_hover);
                if (h) cr_fill_rounded(cr, sx + 5, ry, sw - 10, 26, 5.0, th->surface_hover);
                cr_draw_text(&ui->ren, cr, sx + 14, ry + 13, sw - 28, 11.5, false,
                             h ? th->fg_bright : th->fg, ALIGN_LEFT, arefs[idx].name);
            }
        }
    } else if (ui->overlay == OV_PLAYLIST_MENU) {
        double mw = 196.0;
        double mh = 12.0;
        for (int i = 0; i < ui->pl_menu_count; i++) mh += 28.0 + (ui->pl_menu_items[i].sep ? 9.0 : 0.0);
        cr_fill_rounded(cr, ui->menu_x, ui->menu_y, mw, mh, 10.0, th->surface);
        cr_stroke_rounded(cr, ui->menu_x, ui->menu_y, mw, mh, 10.0, 1.0, th->border);

        double my = ui->menu_y + 6.0;
        for (int i = 0; i < ui->pl_menu_count; i++) {
            PlCtxItem *it = &ui->pl_menu_items[i];
            bool hov = (i == ui->pl_menu_hover);
            if (hov) cr_fill_rounded(cr, ui->menu_x + 5, my, mw - 10, 26, 5.0, th->surface_hover);
            Color tc = it->danger ? th->danger : (hov ? th->fg_bright : th->fg);
            cr_draw_text(&ui->ren, cr, ui->menu_x + 14, my + 13, mw - 28, 11.5,
                         (it->act == PMACT_DELETE && ui->pl_menu_confirm_del), tc, ALIGN_LEFT, it->label);
            my += 28.0;
            if (it->sep) {
                cr_hline(cr, ui->menu_x + 1, ui->menu_x + mw - 1, my + 4.0, th->border);
                my += 9.0;
            }
        }
    } else if (ui->overlay == OV_NEW_PLAYLIST || ui->overlay == OV_RENAME_PLAYLIST) {
        bool is_ren = (ui->overlay == OV_RENAME_PLAYLIST);
        double mw = 360.0, mh = 136.0;
        double ox = floor((ui->lw - mw) * 0.5);
        double oy = floor((ui->lh - mh) * 0.44);
        cr_fill_rounded(cr, ox, oy, mw, mh, 12.0, th->surface);
        cr_stroke_rounded(cr, ox, oy, mw, mh, 12.0, 1.0, th->border_strong);
        cr_draw_text(&ui->ren, cr, ox + 18, oy + 24, mw - 36, 13.0, true, th->fg_bright, ALIGN_LEFT,
                     is_ren ? "Rename Playlist" : "New Playlist");

        cr_fill_rounded(cr, ox + 18, oy + 44, mw - 36, 30, 6.0, th->bg);
        cr_stroke_rounded(cr, ox + 18, oy + 44, mw - 36, 30, 6.0, 1.0, th->border_strong);
        te_draw(&ui->new_pl_te, &ui->ren, cr, ox + 18, oy + 44, mw - 36, 30, 12.0, false, true);

        bool hc = pt_in(ui->mx, ui->my, ox + mw - 166, oy + 92, 68, 28);
        bool ho = pt_in(ui->mx, ui->my, ox + mw - 90, oy + 92, 72, 28);
        if (hc) cr_fill_rounded(cr, ox + mw - 166, oy + 92, 68, 28, 6.0, th->surface_hover);
        cr_draw_text(&ui->ren, cr, ox + mw - 132, oy + 106, 0, 11.5, false, hc ? th->fg_bright : th->muted, ALIGN_CENTER, "Cancel");

        cr_fill_rounded(cr, ox + mw - 90, oy + 92, 72, 28, 6.0, ho ? th->border : th->surface_hover);
        cr_draw_text(&ui->ren, cr, ox + mw - 54, oy + 106, 0, 11.5, true, th->fg_bright, ALIGN_CENTER,
                     is_ren ? "Save" : "Create");
    } else if (ui->overlay == OV_SETTINGS) {
        double px, py, pw, ph;
        settings_popover_rect(ui, &px, &py, &pw, &ph);
        cr_fill_rounded(cr, px, py, pw, ph, 10.0, th->surface);
        cr_stroke_rounded(cr, px, py, pw, ph, 10.0, 1.0, th->border);

        const DaemonSettings *ds = &ui->player.settings;
        double lx = px + 16.0;
        double rx = px + pw - 16.0;

        /* Row 0: Quality (96 / 160 / 320) */
        double r0 = py + 12.0;
        cr_draw_text(&ui->ren, cr, lx, r0 + 12.0, 0, 11.5, false, th->fg, ALIGN_LEFT, "Quality");
        const uint16_t brs[3] = { 96, 160, 320 };
        const char *br_lbl[3] = { "96", "160", "320" };
        for (int i = 0; i < 3; i++) {
            double bx = rx - (3 - i) * 48.0 + 4.0;
            bool act = (ds->bitrate == brs[i]);
            bool hov = pt_in(ui->mx, ui->my, bx, r0, 44.0, 24.0);
            if (act || hov) cr_fill_rounded(cr, bx, r0, 44.0, 24.0, 5.0, th->surface_hover);
            cr_draw_text(&ui->ren, cr, bx + 22.0, r0 + 12.0, 0, 11.0, act,
                         (act || hov) ? th->fg_bright : th->muted, ALIGN_CENTER, br_lbl[i]);
        }

        /* Row 1: Normalize (Off / On) */
        double r1 = py + 46.0;
        cr_draw_text(&ui->ren, cr, lx, r1 + 12.0, 0, 11.5, false, th->fg, ALIGN_LEFT, "Normalize");
        for (int i = 0; i < 2; i++) {
            double bx = rx - (2 - i) * 48.0 + 4.0;
            bool act = (ds->normalisation == (i == 1));
            bool hov = pt_in(ui->mx, ui->my, bx, r1, 44.0, 24.0);
            if (act || hov) cr_fill_rounded(cr, bx, r1, 44.0, 24.0, 5.0, th->surface_hover);
            cr_draw_text(&ui->ren, cr, bx + 22.0, r1 + 12.0, 0, 11.0, act,
                         (act || hov) ? th->fg_bright : th->muted, ALIGN_CENTER, i == 0 ? "Off" : "On");
        }

        /* Row 2: Autoplay (Off / On) */
        double r2 = py + 80.0;
        cr_draw_text(&ui->ren, cr, lx, r2 + 12.0, 0, 11.5, false, th->fg, ALIGN_LEFT, "Autoplay");
        for (int i = 0; i < 2; i++) {
            double bx = rx - (2 - i) * 48.0 + 4.0;
            bool act = (ds->autoplay == (i == 1));
            bool hov = pt_in(ui->mx, ui->my, bx, r2, 44.0, 24.0);
            if (act || hov) cr_fill_rounded(cr, bx, r2, 44.0, 24.0, 5.0, th->surface_hover);
            cr_draw_text(&ui->ren, cr, bx + 22.0, r2 + 12.0, 0, 11.0, act,
                         (act || hov) ? th->fg_bright : th->muted, ALIGN_CENTER, i == 0 ? "Off" : "On");
        }

        /* Row 3: Idle exit (Close / 10m / Never) */
        double r3 = py + 114.0;
        cr_draw_text(&ui->ren, cr, lx, r3 + 12.0, 0, 11.5, false, th->fg, ALIGN_LEFT, "Idle exit");
        const uint64_t idles[3] = { 1, 600, 0 };
        const char *id_lbl[3] = { "Close", "10m", "Never" };
        for (int i = 0; i < 3; i++) {
            double bx = rx - (3 - i) * 54.0 + 4.0;
            bool act = (i == 0) ? (ds->idle_exit_secs > 0 && ds->idle_exit_secs <= 5)
                     : (i == 1) ? (ds->idle_exit_secs > 5)
                     : (ds->idle_exit_secs == 0);
            (void)idles;
            bool hov = pt_in(ui->mx, ui->my, bx, r3, 50.0, 24.0);
            if (act || hov) cr_fill_rounded(cr, bx, r3, 50.0, 24.0, 5.0, th->surface_hover);
            cr_draw_text(&ui->ren, cr, bx + 25.0, r3 + 12.0, 0, 11.0, act,
                         (act || hov) ? th->fg_bright : th->muted, ALIGN_CENTER, id_lbl[i]);
        }

        cr_hline(cr, px + 1.0, px + pw - 1.0, py + 148.0, th->border);

        /* Row 4: Cache limit (256M / 512M / 1G / 2G) */
        double r4 = py + 158.0;
        cr_draw_text(&ui->ren, cr, lx, r4 + 12.0, 0, 11.5, false, th->fg, ALIGN_LEFT, "Cache");
        const uint32_t cszs[4] = { 256, 512, 1024, 2048 };
        const char *cs_lbl[4] = { "256M", "512M", "1G", "2G" };
        for (int i = 0; i < 4; i++) {
            double bx = rx - (4 - i) * 48.0 + 4.0;
            bool act = (ds->cache_size_mb == cszs[i]);
            bool hov = pt_in(ui->mx, ui->my, bx, r4, 44.0, 24.0);
            if (act || hov) cr_fill_rounded(cr, bx, r4, 44.0, 24.0, 5.0, th->surface_hover);
            cr_draw_text(&ui->ren, cr, bx + 22.0, r4 + 12.0, 0, 11.0, act,
                         (act || hov) ? th->fg_bright : th->muted, ALIGN_CENTER, cs_lbl[i]);
        }

        /* Row 5: Used size + Clear button */
        double r5 = py + 192.0;
        char ubuf[48];
        snprintf(ubuf, sizeof(ubuf), "%u MB cached", (unsigned)ui->player.cache_used_mb);
        cr_draw_text(&ui->ren, cr, lx, r5 + 12.0, 0, 11.0, false, th->muted, ALIGN_LEFT, ubuf);
        bool hov_clr = pt_in(ui->mx, ui->my, rx - 56.0, r5, 56.0, 24.0);
        cr_fill_rounded(cr, rx - 56.0, r5, 56.0, 24.0, 5.0, hov_clr ? th->border : th->surface_hover);
        cr_draw_text(&ui->ren, cr, rx - 28.0, r5 + 12.0, 0, 11.0, false,
                     hov_clr ? th->fg_bright : th->fg, ALIGN_CENTER, "Clear");
    }

    /* Transient status pill (bottom right above player bar, vanishes when idle) */
    if (ui->toast[0] && now_mono_ms() < ui->toast_until_ms) {
        double tw = cr_text_width(&ui->ren, cr, 11.5, false, ui->toast) + 28.0;
        if (tw > ui->lw - 40.0) tw = ui->lw - 40.0;
        double tx = ui->lw - tw - 16.0;
        double ty = ui->lh - PLAYER_H - 40.0;
        cr_fill_rounded(cr, tx, ty, tw, 28.0, 8.0, th->surface);
        cr_stroke_rounded(cr, tx, ty, tw, 28.0, 8.0, 1.0, ui->toast_is_err ? th->danger : th->border);
        cr_draw_text(&ui->ren, cr, tx + 14.0, ty + 14.0, tw - 28.0, 11.5, false,
                     ui->toast_is_err ? th->danger : th->fg, ALIGN_LEFT, ui->toast);
    } else if (ui->toast[0]) {
        ui->toast[0] = '\0';
    }
}

/* ==================== CALLBACKS ==================== */

static void on_draw(WlWin *win, cairo_t *cr, int lw, int lh, double scale, void *ud) {
    (void)win;
    AppUi *ui = ud;
    ui->lw = lw;
    ui->lh = lh;
    ui->scale = scale;

    Theme *th = &ui->ren.theme;
    cr_set_color(cr, th->bg);
    cairo_paint(cr);

    draw_topbar(ui, cr);
    draw_sidebar(ui, cr);
    draw_main_pane(ui, cr);
    draw_player_bar(ui, cr);
    draw_overlays(ui, cr);
}

static bool on_frame(WlWin *win, double dt, void *ud) {
    (void)win;
    AppUi *ui = ud;
    double diff = ui->target_scroll_y - ui->scroll_y;
    if (fabs(diff) < 0.5) {
        ui->scroll_y = ui->target_scroll_y;
        return false;
    }
    double k = 1.0 - exp(-20.0 * dt);
    ui->scroll_y += diff * k;
    return true;
}

static void on_resize(WlWin *win, int lw, int lh, double scale, void *ud) {
    (void)win;
    AppUi *ui = ud;
    ui->lw = lw;
    ui->lh = lh;
    ui->scale = scale;
}

static int album_grid_hit(const AppUi *ui, const AlbumList *list, double mx, double mw,
                          double start_y, double x, double y, bool *out_hit_play) {
    if (out_hit_play) *out_hit_play = false;
    const char *q = (ui->view == VIEW_ALBUMS) ? ui->filter_te.buf : "";
    double pad = 18.0, gap = 14.0;
    int cols = (int)((mw - pad * 2 + gap) / (152.0 + gap));
    if (cols < 2) cols = 2;
    double tile_w = floor((mw - pad * 2 - gap * (cols - 1)) / cols);
    double cov_sz = tile_w - 16.0;
    double tile_h = cov_sz + 48.0;

    int vi = 0;
    for (size_t i = 0; i < list->count; i++) {
        const Album *a = &list->items[i];
        if (*q && !ci_contains(a->name, q) && !ci_contains(a->artist, q)) continue;
        int col = vi % cols, row = vi / cols;
        vi++;
        double tx = mx + pad + col * (tile_w + gap);
        double ty = start_y + row * (tile_h + 10.0);
        if (pt_in(x, y, tx, ty, tile_w, tile_h)) {
            if (out_hit_play) {
                double bx = tx + 8 + cov_sz - 28;
                double by = ty + 8 + cov_sz - 28;
                *out_hit_play = pt_in(x, y, bx, by, 22, 22);
            }
            return (int)i;
        }
    }
    return -1;
}

static WlCursorKind compute_cursor(const AppUi *ui, double x, double y) {
    double pby = ui->lh - PLAYER_H;

    if (ui->overlay == OV_TRACK_MENU) {
        if (ui->menu_hover >= 0 || (ui->menu_sub_kind != SUB_NONE && ui->menu_sub_hover >= 0))
            return CURSOR_POINTER;
        return CURSOR_DEFAULT;
    }
    if (ui->overlay == OV_PLAYLIST_MENU) {
        return ui->pl_menu_hover >= 0 ? CURSOR_POINTER : CURSOR_DEFAULT;
    }
    if (ui->overlay == OV_NEW_PLAYLIST || ui->overlay == OV_RENAME_PLAYLIST) {
        double mw = 360.0, mh = 136.0;
        double ox = floor((ui->lw - mw) * 0.5);
        double oy = floor((ui->lh - mh) * 0.44);
        if (pt_in(x, y, ox + 18, oy + 44, mw - 36, 30)) return CURSOR_TEXT;
        if (pt_in(x, y, ox + mw - 166, oy + 92, 68, 28) ||
            pt_in(x, y, ox + mw - 90, oy + 92, 72, 28)) return CURSOR_POINTER;
        return CURSOR_DEFAULT;
    }
    if (ui->overlay == OV_SETTINGS) {
        double gear_x;
        topbar_layout(ui, &gear_x, NULL, NULL, NULL, NULL);
        if (pt_in(x, y, gear_x, 7, 26, 28)) return CURSOR_POINTER;
        double px, py, pw, ph;
        settings_popover_rect(ui, &px, &py, &pw, &ph);
        double rx = px + pw - 16.0;
        if (pt_in(x, y, rx - 3 * 48.0 + 4.0, py + 12.0, 3 * 48.0 - 4.0, 24.0)) return CURSOR_POINTER;
        if (pt_in(x, y, rx - 2 * 48.0 + 4.0, py + 46.0, 2 * 48.0 - 4.0, 24.0)) return CURSOR_POINTER;
        if (pt_in(x, y, rx - 2 * 48.0 + 4.0, py + 80.0, 2 * 48.0 - 4.0, 24.0)) return CURSOR_POINTER;
        if (pt_in(x, y, rx - 3 * 54.0 + 4.0, py + 114.0, 3 * 54.0 - 4.0, 24.0)) return CURSOR_POINTER;
        if (pt_in(x, y, rx - 4 * 48.0 + 4.0, py + 158.0, 4 * 48.0 - 4.0, 24.0)) return CURSOR_POINTER;
        if (pt_in(x, y, rx - 56.0, py + 192.0, 56.0, 24.0)) return CURSOR_POINTER;
        return CURSOR_DEFAULT;
    }

    if (fabs(x - ui->sidebar_w) <= 4.0 && y > TOPBAR_H && y < pby)
        return CURSOR_COL_RESIZE;

    /* Top bar */
    if (y <= TOPBAR_H) {
        if (ui->hist_pos > 0 && pt_in(x, y, 8, 7, 26, 28)) return CURSOR_POINTER;
        if (ui->hist_pos + 1 < ui->hist_count && pt_in(x, y, 34, 7, 26, 28)) return CURSOR_POINTER;
        double gear_x, ref_x, gx, lx, search_r;
        topbar_layout(ui, &gear_x, &ref_x, &gx, &lx, &search_r);
        if (pt_in(x, y, gear_x, 7, 26, 28) || pt_in(x, y, ref_x, 7, 26, 28)) return CURSOR_POINTER;
        if (ui->view == VIEW_ALBUMS || ui->view == VIEW_ARTISTS) {
            if (pt_in(x, y, gx, 8, 24, 26) || pt_in(x, y, lx, 8, 24, 26)) return CURSOR_POINTER;
        }
        if (ui->filter_focused || ui->filter_te.len > 0) {
            double fx = search_r - 216.0;
            if (ui->filter_te.len > 0 && pt_in(x, y, fx + 194, 7, 22, 28)) return CURSOR_POINTER;
            if (pt_in(x, y, fx, 7, 216, 28)) return CURSOR_TEXT;
        } else if (pt_in(x, y, search_r - 78, 7, 78, 28)) {
            return CURSOR_POINTER;
        }
        return CURSOR_DEFAULT;
    }

    /* Bottom player bar */
    if (y >= pby) {
        if (ui->hover_seek && ui->player.has_track) return CURSOR_POINTER;
        if (ui->hover_vol) return CURSOR_POINTER;
        double pcy = pby + PLAYER_H * 0.5;
        double cx = ui->lw * 0.50;
        double tr_y = pby + 23.0;
        double sl_w = 96.0;
        double sl_x = ui->lw - 18.0 - sl_w;
        if (ui->player.has_track) {
            double left_max = ui->lw * 0.28;
            double tmax = fmax(60.0, left_max - 104.0);
            double hx = ui->player_heart_x > 0.0 ? ui->player_heart_x : (72.0 + tmax + 18.0);
            double tw = ui->player_title_w > 0.0 ? ui->player_title_w : tmax;
            if (ui->player.current.album_id[0] &&
                (pt_in(x, y, 16, pcy - 22, 44, 44) || pt_in(x, y, 72, pcy - 20, tw, 20)))
                return CURSOR_POINTER;
            if (y >= pcy && y <= pby + PLAYER_H &&
                hit_artist_link(ui->player.current.artist, ui->player.current.artist_id,
                                ui->player.current.artist_parts, ui->player.current.artist_ids,
                                72.0, tmax, 11.0, x, NULL))
                return CURSOR_POINTER;
            if (pt_in(x, y, hx - 12, pcy - 12, 24, 24)) return CURSOR_POINTER;
        }
        if (pt_in(x, y, cx - 84, tr_y - 12, 24, 24)) return CURSOR_POINTER;
        if (ui->player.can_prev && pt_in(x, y, cx - 48, tr_y - 12, 24, 24)) return CURSOR_POINTER;
        if (pt_in(x, y, cx - 14, tr_y - 13, 28, 26)) return CURSOR_POINTER;
        if (ui->player.can_next && pt_in(x, y, cx + 24, tr_y - 12, 24, 24)) return CURSOR_POINTER;
        if (pt_in(x, y, cx + 60, tr_y - 12, 24, 24)) return CURSOR_POINTER;
        if (lyrics_btn_available(ui) && pt_in(x, y, sl_x - 88, pcy - 13, 26, 26)) return CURSOR_POINTER;
        if (pt_in(x, y, sl_x - 58, pcy - 13, 26, 26)) return CURSOR_POINTER;
        if (pt_in(x, y, sl_x - 30, pcy - 13, 24, 26)) return CURSOR_POINTER;
        return CURSOR_DEFAULT;
    }

    /* Left sidebar */
    if (x < ui->sidebar_w) {
        double ny = TOPBAR_H + 10.0;
        for (int i = 0; i < 6; i++) {
            if (pt_in(x, y, 8, ny + i * 32.0, ui->sidebar_w - 16, 30)) return CURSOR_POINTER;
        }
        double pl_div_y = ny + 6 * 32.0 + 10.0;
        if (pt_in(x, y, ui->sidebar_w - 32, pl_div_y + 8, 24, 24)) return CURSOR_POINTER;
        double list_top = pl_div_y + 36.0;
        if (y >= list_top && x >= 8 && x <= ui->sidebar_w - 8) {
            int idx = (int)((y - list_top + ui->sb_scroll_y) / 30.0);
            if (idx >= 0 && (size_t)idx < ui->playlists.count) return CURSOR_POINTER;
        }
        return CURSOR_DEFAULT;
    }

    /* Main pane */
    double mx = ui->sidebar_w + 1.0;
    double mw = ui->lw - mx;
    if (!auth_has_token(ui->auth) && ui->liked.count == 0 && ui->playlists.count == 0) {
        double cx = mx + mw * 0.5;
        double cy = TOPBAR_H + (pby - TOPBAR_H) * 0.45;
        if (auth_has_client_id(ui->auth) && pt_in(x, y, cx - 76, cy + 44, 152, 30))
            return CURSOR_POINTER;
        return CURSOR_DEFAULT;
    }

    if (ui->view == VIEW_LIKED || ui->view == VIEW_PLAYLIST || ui->view == VIEW_RECENT ||
        ui->view == VIEW_ALBUM_DETAIL || ui->view == VIEW_RADIO) {
        const TrackList *tl = active_raw_tracks(ui);
        bool is_alb = (ui->view == VIEW_ALBUM_DETAIL);
        double rh = is_alb ? COMPACT_ROW_H : ROW_H;
        double y0 = TOPBAR_H - ui->scroll_y;
        double hx = mx + 22 + 86 + 20;
        double ay = y0 + 79.0;
        if (y >= y0 && y < y0 + CTX_HDR_H) {
            if (tl && tl->count > 0 && (pt_in(x, y, hx, ay, 80, 26) || pt_in(x, y, hx + 88, ay, 30, 26)))
                return CURSOR_POINTER;
            if ((is_alb || (ui->view == VIEW_PLAYLIST && !ui->view_playlist.owned && ui->view_id[0])) &&
                pt_in(x, y, hx + 124, ay, 30, 26))
                return CURSOR_POINTER;
            if (is_alb && ui->view_album.artist_id[0] && y >= y0 + 48 && y <= y0 + 70) {
                double max_tw = mw - (hx - mx) - 20.0;
                if (hit_artist_link(ui->view_album.artist, ui->view_album.artist_id,
                                    ui->view_album.artist_parts, ui->view_album.artist_ids,
                                    hx, max_tw, 11.5, x, NULL))
                    return CURSOR_POINTER;
            }
            return CURSOR_DEFAULT;
        }
        if (y >= y0 + CTX_HDR_H && y < y0 + CTX_HDR_H + COLHDR_H && x >= mx + 44)
            return CURSOR_POINTER;
        double list_y = y0 + CTX_HDR_H + COLHDR_H + 4.0;
        if (tl && y >= list_y && x >= mx + 10 && x <= mx + mw - 10) {
            size_t vis_n = 0;
            const char *q = ui->filter_te.buf;
            for (size_t i = 0; i < tl->count; i++)
                if (track_matches_filter(&tl->items[i], q)) vis_n++;
            int row = (int)((y - list_y) / rh);
            if (row >= 0 && (size_t)row < vis_n) return CURSOR_POINTER;
        }
    } else if (ui->view == VIEW_ALBUMS) {
        double y0 = TOPBAR_H + 14.0 - ui->scroll_y;
        if (ui->view_grid) {
            if (album_grid_hit(ui, &ui->albums, mx, mw, y0, x, y, NULL) >= 0) return CURSOR_POINTER;
        } else if (y >= y0 && x >= mx + 12 && x <= mx + mw - 12) {
            int idx = (int)((y - y0) / 44.0);
            int vi = 0;
            for (size_t i = 0; i < ui->albums.count; i++) {
                const Album *a = &ui->albums.items[i];
                if (ui->filter_te.buf[0] && !ci_contains(a->name, ui->filter_te.buf) &&
                    !ci_contains(a->artist, ui->filter_te.buf)) continue;
                if (vi == idx) return CURSOR_POINTER;
                vi++;
            }
        }
    } else if (ui->view == VIEW_ARTISTS) {
        double y0 = TOPBAR_H + 14.0 - ui->scroll_y;
        const char *q = ui->filter_te.buf;
        if (ui->view_grid) {
            double pad = 18.0, gap = 14.0;
            int cols = (int)((mw - pad * 2 + gap) / (144.0 + gap));
            if (cols < 2) cols = 2;
            double tile_w = floor((mw - pad * 2 - gap * (cols - 1)) / cols);
            double cov_sz = tile_w - 16.0;
            double tile_h = cov_sz + 36.0;
            int vi = 0;
            for (size_t i = 0; i < ui->artists.count; i++) {
                if (*q && !ci_contains(ui->artists.items[i].name, q)) continue;
                int col = vi % cols, row = vi / cols;
                vi++;
                if (pt_in(x, y, mx + pad + col * (tile_w + gap), y0 + row * (tile_h + 10.0), tile_w, tile_h))
                    return CURSOR_POINTER;
            }
        } else if (y >= y0 && x >= mx + 12 && x <= mx + mw - 12) {
            int idx = (int)((y - y0) / 44.0);
            int vi = 0;
            for (size_t i = 0; i < ui->artists.count; i++) {
                if (*q && !ci_contains(ui->artists.items[i].name, q)) continue;
                if (vi == idx) return CURSOR_POINTER;
                vi++;
            }
        }
    } else if (ui->view == VIEW_ARTIST_DETAIL) {
        double y0 = TOPBAR_H - ui->scroll_y;
        double hx = mx + 22 + 86 + 20;
        double ay = y0 + 79.0;
        if (ui->view_tracks.count > 0 && (pt_in(x, y, hx, ay, 80, 26) || pt_in(x, y, hx + 88, ay, 30, 26)))
            return CURSOR_POINTER;
        if (ui->view_artist.id[0] && pt_in(x, y, hx + 124, ay, 30, 26))
            return CURSOR_POINTER;
        double cur_y = y0 + CTX_HDR_H + 14.0;
        if (ui->view_tracks.count > 0) {
            cur_y += 18.0;
            size_t vis_n = ui->view_tracks.count > 10 ? 10 : ui->view_tracks.count;
            if (y >= cur_y && y < cur_y + vis_n * ROW_H && x >= mx + 10 && x <= mx + mw - 10)
                return CURSOR_POINTER;
            cur_y += vis_n * ROW_H + 18.0;
        }
        if (ui->artist_albums.count > 0 &&
            album_grid_hit(ui, &ui->artist_albums, mx, mw, cur_y + 28.0, x, y, NULL) >= 0)
            return CURSOR_POINTER;
    } else if (ui->view == VIEW_SEARCH && ui->filter_te.len > 0) {
        double cur_y = TOPBAR_H + 14.0 - ui->scroll_y + 22.0;
        if (ui->search_tracks.count > 0) {
            if (y >= cur_y && y < cur_y + ui->search_tracks.count * ROW_H && x >= mx + 10 && x <= mx + mw - 10)
                return CURSOR_POINTER;
            cur_y += ui->search_tracks.count * ROW_H + 10.0;
            if (ui->search_is_remote && ui->search_has_more) {
                if (pt_in(x, y, mx + 22, cur_y, 108, 26)) return CURSOR_POINTER;
                cur_y += 38.0;
            }
        } else {
            cur_y += 36.0;
        }
        if (ui->search_albums.count > 0) {
            if (album_grid_hit(ui, &ui->search_albums, mx, mw, cur_y + 34.0, x, y, NULL) >= 0)
                return CURSOR_POINTER;
            double pad = 18.0, gap = 14.0;
            int cols = (int)((mw - pad * 2 + gap) / (152.0 + gap));
            if (cols < 2) cols = 2;
            double tile_w = floor((mw - pad * 2 - gap * (cols - 1)) / cols);
            double tile_h = (tile_w - 16.0) + 48.0;
            int rows = ((int)ui->search_albums.count + cols - 1) / cols;
            cur_y += 34.0 + rows * (tile_h + 10.0) + 16.0;
        }
        if (ui->search_artists.count > 0) {
            cur_y += 32.0;
            if (y >= cur_y && y < cur_y + ui->search_artists.count * 40.0 && x >= mx + 12 && x <= mx + mw - 12)
                return CURSOR_POINTER;
            cur_y += ui->search_artists.count * 40.0 + 14.0;
        }
        if (ui->search_playlists.count > 0) {
            cur_y += 32.0;
            if (y >= cur_y && y < cur_y + ui->search_playlists.count * 40.0 && x >= mx + 12 && x <= mx + mw - 12)
                return CURSOR_POINTER;
        }
    } else if (ui->view == VIEW_QUEUE) {
        double cur_y = TOPBAR_H + 14.0 - ui->scroll_y;
        if (ui->player.user_queue_len > 0 && pt_in(x, y, mx + mw - 120, cur_y - 4, 102, 24))
            return CURSOR_POINTER;
        double np_y = cur_y + 24.0;
        if (ui->player.has_track) {
            double tmax = fmax(80.0, mw - 180.0);
            double tw = ui->queue_np_title_w > 0.0 ? ui->queue_np_title_w : tmax;
            if (ui->player.current.album_id[0] &&
                (pt_in(x, y, mx + 44, np_y + 7, 28, 28) || pt_in(x, y, mx + 84, np_y + 4, tw, 18)))
                return CURSOR_POINTER;
            if (y >= np_y + 21 && y <= np_y + 42 &&
                hit_artist_link(ui->player.current.artist, ui->player.current.artist_id,
                                ui->player.current.artist_parts, ui->player.current.artist_ids,
                                mx + 84, tmax, 10.5, x, NULL))
                return CURSOR_POINTER;
        }
        cur_y += 24.0 + (ui->player.has_track ? 48.0 : 40.0) + 14.0 + 22.0;
        if (y >= cur_y && y < cur_y + ui->player.up_next_count * ROW_H && x >= mx + 10 && x <= mx + mw - 10)
            return CURSOR_POINTER;
    } else if (ui->view == VIEW_LYRICS && ui->player.has_track) {
        double hdr_y = TOPBAR_H;
        double body_top = TOPBAR_H + LYRICS_HDR_H;
        if (y < body_top) {
            double hx = mx + 82.0;
            double right_w = (ui->lyrics.synced && ui->lyrics_user_scrolled) ? 210.0 : 145.0;
            double tmax = fmax(80.0, mw - (hx - mx) - right_w);
            double tw = ui->lyrics_hdr_title_w > 0.0 ? ui->lyrics_hdr_title_w : tmax;
            if (ui->player.current.album_id[0] &&
                (pt_in(x, y, mx + 22.0, hdr_y + 14.0, 46.0, 46.0) ||
                 pt_in(x, y, hx, hdr_y + 14.0, tw, 22.0)))
                return CURSOR_POINTER;
            if (y >= hdr_y + 37.0 && y <= hdr_y + 58.0 &&
                hit_artist_link(ui->player.current.artist, ui->player.current.artist_id,
                                ui->player.current.artist_parts, ui->player.current.artist_ids,
                                hx, tmax, 11.5, x, NULL))
                return CURSOR_POINTER;
            if (ui->lyrics.synced && ui->lyrics_user_scrolled &&
                pt_in(x, y, mx + mw - 22.0 - 58.0, hdr_y + 24.0, 58.0, 26.0))
                return CURSOR_POINTER;
        } else if (ui->lyrics.synced && ui->lyrics.count > 0 && ui->lyrics_line_y && ui->lyrics_line_h) {
            for (size_t i = 0; i < ui->lyrics.count && i < ui->lyrics_layout_cap; i++) {
                if (!ui->lyrics.lines[i].text[0]) continue;
                double ly = body_top + ui->lyrics_line_y[i] - ui->scroll_y;
                double lh = ui->lyrics_line_h[i];
                if (pt_in(x, y, ui->lyrics_col_x - 10.0, ly - 5.0, ui->lyrics_col_w + 20.0, lh + 10.0))
                    return CURSOR_POINTER;
            }
        }
    }

    return CURSOR_DEFAULT;
}

static void on_motion(WlWin *win, double x, double y, bool ctrl, bool shift, void *ud) {
    (void)ctrl; (void)shift;
    AppUi *ui = ud;
    ui->mx = x;
    ui->my = y;

    if (ui->resizing_sb) {
        double nw = x;
        if (nw < SIDEBAR_MIN) nw = SIDEBAR_MIN;
        if (nw > SIDEBAR_MAX) nw = SIDEBAR_MAX;
        ui->sidebar_w = nw;
        wl_win_set_cursor(win, CURSOR_COL_RESIZE);
        wl_win_request_redraw(win);
        return;
    }

    double pby = ui->lh - PLAYER_H;
    double cx = ui->lw * 0.50;
    double tl_w = fmin(360.0, fmax(160.0, ui->lw * 0.34));
    double tl_x = cx - tl_w * 0.5;
    double tl_y = pby + 48.0;
    double sl_w = 96.0;
    double sl_x = ui->lw - 18.0 - sl_w;
    double pcy = pby + PLAYER_H * 0.5;

    if (ui->dragging_seek) {
        double f = (x - tl_x) / tl_w;
        if (f < 0.0) f = 0.0;
        if (f > 1.0) f = 1.0;
        ui->drag_seek_frac = f;
        wl_win_set_cursor(win, CURSOR_GRABBING);
        wl_win_request_redraw(win);
        return;
    }
    if (ui->dragging_vol) {
        double f = (x - sl_x) / sl_w;
        if (f < 0.0) f = 0.0;
        if (f > 1.0) f = 1.0;
        uint8_t nv = (uint8_t)lround(f * 100.0);
        if (nv != ui->player.volume) {
            ui->player.volume = nv;
            ipc_set_volume(ui->ipc, nv);
        }
        wl_win_set_cursor(win, CURSOR_GRABBING);
        wl_win_request_redraw(win);
        return;
    }

    ui->hover_seek = (ui->overlay == OV_NONE) && pt_in(x, y, tl_x - 4, tl_y - 10, tl_w + 8, 20);
    ui->hover_vol  = (ui->overlay == OV_NONE) && pt_in(x, y, sl_x - 4, pcy - 12, sl_w + 8, 24);

    if (ui->overlay == OV_TRACK_MENU) {
        double mw = 216.0;
        double my = ui->menu_y + 6.0;
        int nh = -1;
        double sub_y_pl = ui->menu_y, sub_y_art = ui->menu_y;
        for (int i = 0; i < ui->menu_count; i++) {
            if (ui->menu_items[i].act == MACT_ADD_PL_SUB) sub_y_pl = my;
            if (ui->menu_items[i].act == MACT_GO_ARTIST_SUB) sub_y_art = my;
            if (pt_in(x, y, ui->menu_x, my, mw, 28)) nh = i;
            my += 28.0 + (ui->menu_items[i].sep ? 9.0 : 0.0);
        }
        if (nh >= 0) {
            ui->menu_hover = nh;
            if (ui->menu_items[nh].act == MACT_ADD_PL_SUB) {
                if (ui->menu_sub_kind != SUB_PLAYLIST) ui->menu_sub_scroll = 0;
                ui->menu_sub_kind = SUB_PLAYLIST;
            } else if (ui->menu_items[nh].act == MACT_GO_ARTIST_SUB) {
                ui->menu_sub_kind = SUB_ARTIST;
            } else {
                ui->menu_sub_kind = SUB_NONE;
            }
        } else {
            ui->menu_hover = -1;
        }
        ui->menu_sub_hover = -1;
        if (ui->menu_sub_kind != SUB_NONE) {
            int sub_n = 0;
            double sub_y = ui->menu_y;
            double sw = 196.0;
            if (ui->menu_sub_kind == SUB_PLAYLIST) {
                for (size_t i = 0; i < ui->playlists.count; i++)
                    if (ui->playlists.items[i].owned) sub_n++;
                if (sub_n > 12) sub_n = 12;
                sub_y = sub_y_pl;
                sw = 204.0;
            } else {
                ArtistRef arefs[MAX_ARTIST_REFS];
                sub_n = split_artist_refs(ui->menu_track.artist, ui->menu_track.artist_id,
                                          ui->menu_track.artist_parts, ui->menu_track.artist_ids,
                                          arefs, MAX_ARTIST_REFS);
                sub_y = sub_y_art;
            }
            double sh = 12.0 + (sub_n > 0 ? sub_n : 1) * 28.0;
            double sx = ui->menu_x + mw + 4.0;
            if (sx + sw > ui->lw - 8.0) sx = ui->menu_x - sw - 4.0;
            double sy = sub_y - 6.0;
            if (sy + sh > ui->lh - PLAYER_H - 8.0) sy = ui->lh - PLAYER_H - sh - 8.0;
            if (sy < TOPBAR_H + 6.0) sy = TOPBAR_H + 6.0;
            if (pt_in(x, y, sx, sy + 6, sw, sub_n * 28.0)) {
                ui->menu_sub_hover = (int)((y - (sy + 6.0)) / 28.0);
            }
        }
        wl_win_set_cursor(win, compute_cursor(ui, x, y));
        wl_win_request_redraw(win);
        return;
    }

    if (ui->overlay == OV_PLAYLIST_MENU) {
        double mw = 196.0;
        double my = ui->menu_y + 6.0;
        int nh = -1;
        for (int i = 0; i < ui->pl_menu_count; i++) {
            if (pt_in(x, y, ui->menu_x, my, mw, 28.0)) nh = i;
            my += 28.0 + (ui->pl_menu_items[i].sep ? 9.0 : 0.0);
        }
        if (nh != ui->pl_menu_hover) {
            ui->pl_menu_hover = nh;
            wl_win_request_redraw(win);
        }
        wl_win_set_cursor(win, compute_cursor(ui, x, y));
        return;
    }

    /* Skip full-window redraws when pointer glides across empty margins of Lyrics view */
    bool in_lyr_margin = (ui->overlay == OV_NONE && ui->view == VIEW_LYRICS &&
                          y > TOPBAR_H + LYRICS_HDR_H && y < pby && x > ui->sidebar_w + 6.0 &&
                          (x < ui->lyrics_col_x - 14.0 || x > ui->lyrics_col_x + ui->lyrics_col_w + 14.0));
    wl_win_set_cursor(win, compute_cursor(ui, x, y));
    if (in_lyr_margin && ui->last_in_lyrics_margin) {
        return;
    }
    ui->last_in_lyrics_margin = in_lyr_margin;
    wl_win_request_redraw(win);
}

static void on_leave(WlWin *win, void *ud) {
    (void)win;
    AppUi *ui = ud;
    ui->mx = -1000.0;
    ui->my = -1000.0;
    ui->hover_seek = false;
    ui->hover_vol = false;
    wl_win_request_redraw(ui->win);
}

static void handle_album_grid_click(AppUi *ui, const AlbumList *list, double mx, double mw,
                                    double start_y, double x, double y, uint32_t btn) {
    if (btn != BTN_LEFT) return;
    bool hit_play = false;
    int hit = album_grid_hit(ui, list, mx, mw, start_y, x, y, &hit_play);
    if (hit >= 0) {
        const Album *a = &list->items[hit];
        if (hit_play) {
            AlbumCacheEntry *ce = album_cache_find(ui, a->id);
            if (ce && ce->tracks.count > 0) {
                char curi[96];
                snprintf(curi, sizeof(curi), "spotify:album:%s", a->id);
                ipc_play_context(ui->ipc, curi, &ce->tracks, 0);
            } else {
                api_fetch_album_play(ui->api, a->id);
            }
        } else {
            nav_load_view(ui, VIEW_ALBUM_DETAIL, a->id, a->name, true);
        }
    }
}

static void on_button(WlWin *win, double x, double y, uint32_t btn, bool pressed,
                      bool is_dbl, bool ctrl, bool shift, bool alt, void *ud) {
    (void)ctrl; (void)shift; (void)alt;
    AppUi *ui = ud;
    ui->mx = x;
    ui->my = y;

    /* Mouse back / forward */
    if (pressed && btn == BTN_SIDE)  { nav_back(ui); return; }
    if (pressed && btn == BTN_EXTRA) { nav_forward(ui); return; }

    if (!pressed) {
        if (ui->resizing_sb) { ui->resizing_sb = false; wl_win_set_cursor(win, CURSOR_DEFAULT); }
        if (ui->dragging_seek) {
            ui->dragging_seek = false;
            if (ui->player.has_track && ui->player.current.duration_ms > 0) {
                uint32_t pos = (uint32_t)(ui->drag_seek_frac * ui->player.current.duration_ms);
                ui->player.position_ms = pos;
                ui->player.timestamp_ms = now_mono_ms();
                ipc_seek(ui->ipc, pos);
            }
            wl_win_request_redraw(win);
        }
        if (ui->dragging_vol) { ui->dragging_vol = false; wl_win_request_redraw(win); }
        return;
    }

    /* Overlay clicks */
    if (ui->overlay == OV_TRACK_MENU) {
        if (btn == BTN_LEFT) {
            double mw = 216.0;
            double mh = 12.0;
            double sub_y_pl = ui->menu_y, sub_y_art = ui->menu_y;
            double my_scan = ui->menu_y + 6.0;
            for (int i = 0; i < ui->menu_count; i++) {
                if (ui->menu_items[i].act == MACT_ADD_PL_SUB) sub_y_pl = my_scan;
                if (ui->menu_items[i].act == MACT_GO_ARTIST_SUB) sub_y_art = my_scan;
                double step = 28.0 + (ui->menu_items[i].sep ? 9.0 : 0.0);
                mh += step;
                my_scan += step;
            }
            /* Submenu click first (only when click is actually inside submenu rect) */
            if (ui->menu_sub_kind != SUB_NONE) {
                int sub_n = 0;
                double sub_y = ui->menu_y;
                double sw = 196.0;
                ArtistRef arefs[MAX_ARTIST_REFS];
                if (ui->menu_sub_kind == SUB_PLAYLIST) {
                    for (size_t i = 0; i < ui->playlists.count; i++)
                        if (ui->playlists.items[i].owned) sub_n++;
                    if (sub_n > 12) sub_n = 12;
                    sub_y = sub_y_pl;
                    sw = 204.0;
                } else {
                    sub_n = split_artist_refs(ui->menu_track.artist, ui->menu_track.artist_id,
                                              ui->menu_track.artist_parts, ui->menu_track.artist_ids,
                                              arefs, MAX_ARTIST_REFS);
                    sub_y = sub_y_art;
                }
                double sh = 12.0 + (sub_n > 0 ? sub_n : 1) * 28.0;
                double sx = ui->menu_x + mw + 4.0;
                if (sx + sw > ui->lw - 8.0) sx = ui->menu_x - sw - 4.0;
                double sy = sub_y - 6.0;
                if (sy + sh > ui->lh - PLAYER_H - 8.0) sy = ui->lh - PLAYER_H - sh - 8.0;
                if (sy < TOPBAR_H + 6.0) sy = TOPBAR_H + 6.0;
                if (pt_in(x, y, sx, sy + 6.0, sw, sub_n * 28.0)) {
                    int sidx = (int)((y - (sy + 6.0)) / 28.0);
                    if (ui->menu_sub_kind == SUB_PLAYLIST) {
                        int target = sidx + ui->menu_sub_scroll;
                        int idx = 0;
                        for (size_t i = 0; i < ui->playlists.count; i++) {
                            if (!ui->playlists.items[i].owned) continue;
                            if (idx == target) {
                                api_add_to_playlist(ui->api, ui->playlists.items[i].id, ui->menu_track.uri);
                                show_toast(ui, "Added to playlist", false);
                                ui->overlay = OV_NONE;
                                wl_win_request_redraw(win);
                                return;
                            }
                            idx++;
                        }
                    } else if (sidx >= 0 && sidx < sub_n && arefs[sidx].id[0]) {
                        ArtistRef sel = arefs[sidx];
                        ui->overlay = OV_NONE;
                        nav_load_view(ui, VIEW_ARTIST_DETAIL, sel.id, sel.name, true);
                        return;
                    }
                }
            }
            /* Main menu click (only when click is inside main menu rect) */
            if (pt_in(x, y, ui->menu_x, ui->menu_y, mw, mh)) {
                double my_c = ui->menu_y + 6.0;
                for (int i = 0; i < ui->menu_count; i++) {
                    if (pt_in(x, y, ui->menu_x, my_c, mw, 28.0)) {
                        if (ui->menu_items[i].act == MACT_ADD_PL_SUB) {
                            ui->menu_sub_kind = SUB_PLAYLIST;
                            wl_win_request_redraw(win);
                            return;
                        }
                        if (ui->menu_items[i].act == MACT_GO_ARTIST_SUB) {
                            ui->menu_sub_kind = SUB_ARTIST;
                            wl_win_request_redraw(win);
                            return;
                        }
                        exec_menu_action(ui, ui->menu_items[i].act);
                        return;
                    }
                    my_c += 28.0 + (ui->menu_items[i].sep ? 9.0 : 0.0);
                }
                return;
            }
        }
        ui->overlay = OV_NONE;
        wl_win_request_redraw(win);
        return;
    }

    if (ui->overlay == OV_PLAYLIST_MENU) {
        if (btn == BTN_LEFT) {
            double mw = 196.0;
            double mh = 12.0;
            for (int i = 0; i < ui->pl_menu_count; i++) mh += 28.0 + (ui->pl_menu_items[i].sep ? 9.0 : 0.0);
            if (pt_in(x, y, ui->menu_x, ui->menu_y, mw, mh)) {
                double my_c = ui->menu_y + 6.0;
                for (int i = 0; i < ui->pl_menu_count; i++) {
                    if (pt_in(x, y, ui->menu_x, my_c, mw, 28.0)) {
                        exec_playlist_menu_action(ui, ui->pl_menu_items[i].act);
                        return;
                    }
                    my_c += 28.0 + (ui->pl_menu_items[i].sep ? 9.0 : 0.0);
                }
                return;
            }
        }
        ui->overlay = OV_NONE;
        ui->pl_menu_confirm_del = false;
        wl_win_request_redraw(win);
        return;
    }

    if (ui->overlay == OV_NEW_PLAYLIST || ui->overlay == OV_RENAME_PLAYLIST) {
        bool is_ren = (ui->overlay == OV_RENAME_PLAYLIST);
        double mw = 360.0, mh = 136.0;
        double ox = floor((ui->lw - mw) * 0.5);
        double oy = floor((ui->lh - mh) * 0.44);
        if (btn == BTN_LEFT && pt_in(x, y, ox + mw - 90, oy + 92, 72, 28)) {
            if (ui->new_pl_te.len > 0) {
                if (is_ren) {
                    api_rename_playlist(ui->api, ui->rename_pl_id, ui->new_pl_te.buf);
                    show_toast(ui, "Renaming playlist...", false);
                } else {
                    api_create_playlist(ui->api, ui->new_pl_te.buf);
                    show_toast(ui, "Creating playlist...", false);
                }
            }
            ui->overlay = OV_NONE;
            wl_win_request_redraw(win);
            return;
        }
        if (btn == BTN_LEFT && pt_in(x, y, ox + mw - 166, oy + 92, 68, 28)) {
            ui->overlay = OV_NONE;
            wl_win_request_redraw(win);
            return;
        }
        if (!pt_in(x, y, ox, oy, mw, mh)) {
            ui->overlay = OV_NONE;
            wl_win_request_redraw(win);
        }
        return;
    }

    if (ui->overlay == OV_SETTINGS) {
        double px, py, pw, ph;
        settings_popover_rect(ui, &px, &py, &pw, &ph);
        if (btn == BTN_LEFT && pt_in(x, y, px, py, pw, ph)) {
            double rx = px + pw - 16.0;
            DaemonSettings ns = ui->player.settings;
            bool changed = false;

            const uint16_t brs[3] = { 96, 160, 320 };
            for (int i = 0; i < 3; i++) {
                double bx = rx - (3 - i) * 48.0 + 4.0;
                if (pt_in(x, y, bx, py + 12.0, 44.0, 24.0)) { ns.bitrate = brs[i]; changed = true; }
            }
            for (int i = 0; i < 2; i++) {
                double bx = rx - (2 - i) * 48.0 + 4.0;
                if (pt_in(x, y, bx, py + 46.0, 44.0, 24.0)) { ns.normalisation = (i == 1); changed = true; }
                if (pt_in(x, y, bx, py + 80.0, 44.0, 24.0)) { ns.autoplay = (i == 1); changed = true; }
            }
            const uint64_t idles[3] = { 1, 600, 0 };
            for (int i = 0; i < 3; i++) {
                double bx = rx - (3 - i) * 54.0 + 4.0;
                if (pt_in(x, y, bx, py + 114.0, 50.0, 24.0)) { ns.idle_exit_secs = idles[i]; changed = true; }
            }
            const uint32_t cszs[4] = { 256, 512, 1024, 2048 };
            for (int i = 0; i < 4; i++) {
                double bx = rx - (4 - i) * 48.0 + 4.0;
                if (pt_in(x, y, bx, py + 158.0, 44.0, 24.0)) { ns.cache_size_mb = cszs[i]; changed = true; }
            }
            if (changed) {
                ui->player.settings = ns;
                ipc_update_settings(ui->ipc, &ns);
                wl_win_request_redraw(win);
                return;
            }
            if (pt_in(x, y, rx - 56.0, py + 192.0, 56.0, 24.0)) {
                ipc_clear_cache(ui->ipc);
                covers_clear_disk(ui->covers);
                ui->player.cache_used_mb = 0;
                show_toast(ui, "Audio & cover cache cleared", false);
                wl_win_request_redraw(win);
                return;
            }
            return;
        }
        ui->overlay = OV_NONE;
        wl_win_set_cursor(win, compute_cursor(ui, x, y));
        wl_win_request_redraw(win);
        return;
    }

    double pby = ui->lh - PLAYER_H;

    /* Sidebar resize drag */
    if (btn == BTN_LEFT && fabs(x - ui->sidebar_w) <= 4.0 && y > TOPBAR_H && y < pby) {
        ui->resizing_sb = true;
        return;
    }

    /* ---- TOP BAR ---- */
    if (y <= TOPBAR_H && btn == BTN_LEFT) {
        if (pt_in(x, y, 8, 7, 26, 28)) { nav_back(ui); return; }
        if (pt_in(x, y, 34, 7, 26, 28)) { nav_forward(ui); return; }

        double gear_x, ref_x, gx, lx, search_r;
        topbar_layout(ui, &gear_x, &ref_x, &gx, &lx, &search_r);
        if (pt_in(x, y, gear_x, 7, 26, 28)) {
            ui->overlay = (ui->overlay == OV_SETTINGS) ? OV_NONE : OV_SETTINGS;
            if (ui->overlay == OV_SETTINGS) ipc_get_cache_usage(ui->ipc);
            wl_win_set_cursor(win, compute_cursor(ui, x, y));
            wl_win_request_redraw(win);
            return;
        }
        if (pt_in(x, y, ref_x, 7, 26, 28)) {
            api_sync_library(ui->api, true);
            show_toast(ui, "Syncing Spotify library...", false);
            return;
        }
        if (ui->view == VIEW_ALBUMS || ui->view == VIEW_ARTISTS) {
            if (pt_in(x, y, gx, 8, 24, 26)) { ui->view_grid = true; wl_win_request_redraw(win); return; }
            if (pt_in(x, y, lx, 8, 24, 26)) { ui->view_grid = false; wl_win_request_redraw(win); return; }
        }
        if (ui->filter_focused || ui->filter_te.len > 0) {
            double fx = search_r - 216.0;
            if (ui->filter_te.len > 0 && pt_in(x, y, fx + 194, 7, 22, 28)) {
                te_clear(&ui->filter_te);
                ui->filter_focused = false;
                wl_win_request_redraw(win);
                return;
            }
            if (pt_in(x, y, fx, 7, 216, 28)) {
                ui->filter_focused = true;
                wl_win_request_redraw(win);
                return;
            }
        } else if (pt_in(x, y, search_r - 78, 7, 78, 28)) {
            ui->filter_focused = true;
            wl_win_request_redraw(win);
            return;
        }
        ui->filter_focused = false;
        wl_win_request_redraw(win);
        return;
    }

    ui->filter_focused = false;

    /* ---- BOTTOM PLAYER BAR ---- */
    if (y >= pby && btn == BTN_RIGHT) {
        if (ui->player.has_track && x < ui->lw * 0.32) {
            open_track_menu(ui, &ui->player.current, x, y);
        }
        return;
    }
    if (y >= pby && btn == BTN_LEFT) {
        double pcy = pby + PLAYER_H * 0.5;
        double cx = ui->lw * 0.50;
        double tr_y = pby + 23.0;
        double tl_w = fmin(360.0, fmax(160.0, ui->lw * 0.34));
        double tl_x = cx - tl_w * 0.5;
        double tl_y = pby + 48.0;
        double sl_w = 96.0;
        double sl_x = ui->lw - 18.0 - sl_w;

        /* Left: Cover / Title -> Album, individual Artist -> Artist, Heart -> Toggle Like */
        if (ui->player.has_track) {
            double left_max = ui->lw * 0.28;
            double tmax = fmax(60.0, left_max - 104.0);
            double hx = ui->player_heart_x > 0.0 ? ui->player_heart_x : (72.0 + tmax + 18.0);
            double tw = ui->player_title_w > 0.0 ? ui->player_title_w : tmax;
            if ((pt_in(x, y, 16, pcy - 22, 44, 44) || pt_in(x, y, 72, pcy - 20, tw, 20)) &&
                ui->player.current.album_id[0]) {
                nav_load_view(ui, VIEW_ALBUM_DETAIL, ui->player.current.album_id, ui->player.current.album, true);
                return;
            }
            if (y >= pcy && y <= pby + PLAYER_H) {
                ArtistRef hit;
                if (hit_artist_link(ui->player.current.artist, ui->player.current.artist_id,
                                    ui->player.current.artist_parts, ui->player.current.artist_ids,
                                    72.0, tmax, 11.0, x, &hit)) {
                    nav_load_view(ui, VIEW_ARTIST_DETAIL, hit.id, hit.name, true);
                    return;
                }
            }
            if (pt_in(x, y, hx - 12, pcy - 12, 24, 24)) {
                api_toggle_like(ui->api, &ui->player.current, !ui->player.current.liked);
                return;
            }
        }

        /* Transport buttons */
        if (pt_in(x, y, cx - 84, tr_y - 12, 24, 24)) { ipc_set_shuffle(ui->ipc, !ui->player.shuffle); return; }
        if (pt_in(x, y, cx - 48, tr_y - 12, 24, 24)) { ipc_cmd_simple(ui->ipc, "prev"); return; }
        if (pt_in(x, y, cx - 14, tr_y - 13, 28, 26)) { ipc_cmd_simple(ui->ipc, "toggle"); return; }
        if (pt_in(x, y, cx + 24, tr_y - 12, 24, 24)) { ipc_cmd_simple(ui->ipc, "next"); return; }
        if (pt_in(x, y, cx + 60, tr_y - 12, 24, 24)) {
            RepeatKind nr = (ui->player.repeat == REP_OFF) ? REP_CONTEXT
                          : (ui->player.repeat == REP_CONTEXT) ? REP_TRACK : REP_OFF;
            ipc_set_repeat(ui->ipc, nr);
            return;
        }

        /* Seekbar drag */
        if (pt_in(x, y, tl_x - 4, tl_y - 10, tl_w + 8, 20) && ui->player.has_track) {
            ui->dragging_seek = true;
            double f = (x - tl_x) / tl_w;
            ui->drag_seek_frac = f < 0.0 ? 0.0 : (f > 1.0 ? 1.0 : f);
            wl_win_request_redraw(win);
            return;
        }

        /* Lyrics toggle */
        if (pt_in(x, y, sl_x - 88, pcy - 13, 26, 26)) {
            if (ui->view == VIEW_LYRICS) nav_back(ui);
            else if (lyrics_btn_available(ui)) nav_load_view(ui, VIEW_LYRICS, "", "Lyrics", true);
            return;
        }

        /* Queue toggle */
        if (pt_in(x, y, sl_x - 58, pcy - 13, 26, 26)) {
            if (ui->view == VIEW_QUEUE) nav_back(ui);
            else nav_load_view(ui, VIEW_QUEUE, "", "Queue", true);
            return;
        }

        /* Speaker mute toggle */
        if (pt_in(x, y, sl_x - 30, pcy - 13, 24, 26)) {
            if (ui->player.volume > 0) {
                ui->pre_mute_vol = ui->player.volume;
                ui->player.volume = 0;
            } else {
                ui->player.volume = ui->pre_mute_vol > 0 ? ui->pre_mute_vol : 80;
            }
            ipc_set_volume(ui->ipc, ui->player.volume);
            wl_win_request_redraw(win);
            return;
        }

        /* Volume slider drag */
        if (pt_in(x, y, sl_x - 4, pcy - 12, sl_w + 8, 24)) {
            ui->dragging_vol = true;
            double f = (x - sl_x) / sl_w;
            if (f < 0.0) f = 0.0;
            if (f > 1.0) f = 1.0;
            ui->player.volume = (uint8_t)lround(f * 100.0);
            ipc_set_volume(ui->ipc, ui->player.volume);
            wl_win_request_redraw(win);
            return;
        }
        return;
    }

    /* ---- LEFT SIDEBAR ---- */
    if (x < ui->sidebar_w && btn == BTN_RIGHT) {
        double list_top = TOPBAR_H + 10.0 + 6 * 32.0 + 10.0 + 36.0;
        if (y >= list_top) {
            int idx = (int)((y - list_top + ui->sb_scroll_y) / 30.0);
            if (idx >= 0 && (size_t)idx < ui->playlists.count) {
                open_playlist_menu(ui, &ui->playlists.items[idx], x, y);
            }
        }
        return;
    }
    if (x < ui->sidebar_w && btn == BTN_LEFT) {
        double ny = TOPBAR_H + 10.0;
        ViewKind vks[6] = { VIEW_SEARCH, VIEW_LIKED, VIEW_ALBUMS, VIEW_ARTISTS, VIEW_QUEUE, VIEW_RECENT };
        for (int i = 0; i < 6; i++) {
            if (pt_in(x, y, 8, ny + i * 32.0, ui->sidebar_w - 16, 30)) {
                nav_load_view(ui, vks[i], "", "", true);
                return;
            }
        }
        double pl_div_y = ny + 6 * 32.0 + 10.0;
        if (pt_in(x, y, ui->sidebar_w - 32, pl_div_y + 8, 24, 24)) {
            te_clear(&ui->new_pl_te);
            ui->overlay = OV_NEW_PLAYLIST;
            wl_win_request_redraw(win);
            return;
        }
        double list_top = pl_div_y + 36.0;
        if (y >= list_top) {
            int idx = (int)((y - list_top + ui->sb_scroll_y) / 30.0);
            if (idx >= 0 && (size_t)idx < ui->playlists.count) {
                const Playlist *p = &ui->playlists.items[idx];
                nav_load_view(ui, VIEW_PLAYLIST, p->id, p->name, true);
            }
        }
        return;
    }

    /* ---- MAIN PANE ---- */
    double mx = ui->sidebar_w + 1.0;
    double mw = ui->lw - mx;

    /* Auth CTA button if not logged in */
    if (!auth_has_token(ui->auth) && ui->liked.count == 0 && ui->playlists.count == 0) {
        double cx = mx + mw * 0.5;
        double cy = TOPBAR_H + (pby - TOPBAR_H) * 0.45;
        if (btn == BTN_LEFT && auth_has_client_id(ui->auth) && pt_in(x, y, cx - 76, cy + 44, 152, 30)) {
            api_start_login(ui->api);
            show_toast(ui, "Opening browser for Spotify login...", false);
        }
        return;
    }

    if (ui->view == VIEW_LIKED || ui->view == VIEW_PLAYLIST || ui->view == VIEW_RECENT ||
        ui->view == VIEW_ALBUM_DETAIL || ui->view == VIEW_RADIO) {
        const TrackList *tl = active_raw_tracks(ui);
        size_t vis_n = 0;
        size_t *vis = build_visible_indices(ui, tl, &vis_n);
        bool is_alb = (ui->view == VIEW_ALBUM_DETAIL);
        double rh = is_alb ? COMPACT_ROW_H : ROW_H;
        double y0 = TOPBAR_H - ui->scroll_y;

        /* Context header action buttons */
        if (btn == BTN_LEFT && y >= y0 && y < y0 + CTX_HDR_H) {
            double hx = mx + 22 + 86 + 20;
            double ay = y0 + 79.0;
            if (pt_in(x, y, hx, ay, 80, 26) && vis_n > 0) {
                play_from_active_list(ui, tl, vis, vis_n, 0, false);
            } else if (pt_in(x, y, hx + 88, ay, 30, 26) && vis_n > 0) {
                ipc_set_shuffle(ui->ipc, true);
                play_from_active_list(ui, tl, vis, vis_n, 0, true);
            } else if (is_alb && pt_in(x, y, hx + 124, ay, 30, 26)) {
                api_toggle_save_album(ui->api, &ui->view_album, !ui->view_album.saved);
            } else if (ui->view == VIEW_PLAYLIST && !ui->view_playlist.owned && ui->view_id[0] &&
                       pt_in(x, y, hx + 124, ay, 30, 26)) {
                api_toggle_follow_playlist(ui->api, &ui->view_playlist, !ui->view_playlist_saved);
            } else if (is_alb && y >= y0 + 48 && y <= y0 + 70 && ui->view_album.artist_id[0]) {
                double max_tw = mw - (hx - mx) - 20.0;
                ArtistRef hit;
                if (hit_artist_link(ui->view_album.artist, ui->view_album.artist_id,
                                    ui->view_album.artist_parts, ui->view_album.artist_ids,
                                    hx, max_tw, 11.5, x, &hit)) {
                    nav_load_view(ui, VIEW_ARTIST_DETAIL, hit.id, hit.name, true);
                }
            }
            free(vis);
            return;
        }

        /* Column header sorting */
        if (btn == BTN_LEFT && y >= y0 + CTX_HDR_H && y < y0 + CTX_HDR_H + COLHDR_H) {
            SortCol nc = SORT_DEFAULT;
            if (x >= mx + 44 && x < mx + mw * 0.54) nc = SORT_TITLE;
            else if (!is_alb && x >= mx + mw * 0.54 && x < mx + mw - 90) nc = SORT_ALBUM;
            else if (x >= mx + mw - 90) nc = SORT_DURATION;
            if (nc == ui->sort_col) ui->sort_desc = !ui->sort_desc;
            else { ui->sort_col = nc; ui->sort_desc = false; }
            wl_win_request_redraw(win);
            free(vis);
            return;
        }

        /* Track rows */
        double list_y = y0 + CTX_HDR_H + COLHDR_H + 4.0;
        if (y >= list_y && vis_n > 0) {
            int row = (int)((y - list_y) / rh);
            if (row >= 0 && (size_t)row < vis_n) {
                const Track *t = &tl->items[vis[row]];
                double c_hrt = mx + mw - 76.0;
                double ry = list_y + row * rh;
                double rcy = ry + rh * 0.5;
                double tx = mx + 52.0 + 38.0;
                double c_alb = mx + mw * 0.56;
                double tmax = fmax(40.0, c_alb - tx - 14.0);
                double amax = c_hrt - c_alb - 16.0;
                double albw = fmin(amax, (double)utf8_glyph_count(t->album) * (11.5 * 0.602) + 2.0);
                if (btn == BTN_RIGHT) {
                    ui->sel_idx = row;
                    open_track_menu(ui, t, x, y);
                } else if (btn == BTN_LEFT) {
                    ArtistRef ahit;
                    if (fabs(x - c_hrt) <= 14.0) {
                        api_toggle_like(ui->api, t, !t->liked);
                    } else if (!is_alb && !is_dbl && y >= rcy && y <= ry + rh &&
                               hit_artist_link(t->artist, t->artist_id, t->artist_parts, t->artist_ids,
                                               tx, tmax, 10.5, x, &ahit)) {
                        nav_load_view(ui, VIEW_ARTIST_DETAIL, ahit.id, ahit.name, true);
                    } else if (!is_alb && !is_dbl && t->album_id[0] && amax > 30.0 &&
                               x >= c_alb && x <= c_alb + albw) {
                        nav_load_view(ui, VIEW_ALBUM_DETAIL, t->album_id, t->album, true);
                    } else if (x < mx + 48.0 || is_dbl) {
                        ui->sel_idx = row;
                        play_from_active_list(ui, tl, vis, vis_n, (size_t)row, false);
                    } else {
                        ui->sel_idx = row;
                        wl_win_request_redraw(win);
                    }
                }
            }
        }
        free(vis);
    } else if (ui->view == VIEW_ALBUMS) {
        double y0 = TOPBAR_H + 14.0 - ui->scroll_y;
        if (ui->view_grid) {
            handle_album_grid_click(ui, &ui->albums, mx, mw, y0, x, y, btn);
        } else if (btn == BTN_LEFT && y >= y0) {
            int idx = (int)((y - y0) / 44.0);
            int vi = 0;
            for (size_t i = 0; i < ui->albums.count; i++) {
                const Album *a = &ui->albums.items[i];
                if (ui->filter_te.buf[0] && !ci_contains(a->name, ui->filter_te.buf) &&
                    !ci_contains(a->artist, ui->filter_te.buf)) continue;
                if (vi == idx) { nav_load_view(ui, VIEW_ALBUM_DETAIL, a->id, a->name, true); break; }
                vi++;
            }
        }
    } else if (ui->view == VIEW_ARTISTS && btn == BTN_LEFT) {
        double y0 = TOPBAR_H + 14.0 - ui->scroll_y;
        const char *q = ui->filter_te.buf;
        if (ui->view_grid) {
            double pad = 18.0, gap = 14.0;
            int cols = (int)((mw - pad * 2 + gap) / (144.0 + gap));
            if (cols < 2) cols = 2;
            double tile_w = floor((mw - pad * 2 - gap * (cols - 1)) / cols);
            double cov_sz = tile_w - 16.0;
            double tile_h = cov_sz + 36.0;
            int vi = 0;
            for (size_t i = 0; i < ui->artists.count; i++) {
                const Artist *a = &ui->artists.items[i];
                if (*q && !ci_contains(a->name, q)) continue;
                int col = vi % cols, row = vi / cols;
                vi++;
                double tx = mx + pad + col * (tile_w + gap);
                double ty = y0 + row * (tile_h + 10.0);
                if (pt_in(x, y, tx, ty, tile_w, tile_h)) {
                    nav_load_view(ui, VIEW_ARTIST_DETAIL, a->id, a->name, true);
                    return;
                }
            }
        } else if (y >= y0) {
            int idx = (int)((y - y0) / 44.0);
            int vi = 0;
            for (size_t i = 0; i < ui->artists.count; i++) {
                const Artist *a = &ui->artists.items[i];
                if (*q && !ci_contains(a->name, q)) continue;
                if (vi == idx) { nav_load_view(ui, VIEW_ARTIST_DETAIL, a->id, a->name, true); break; }
                vi++;
            }
        }
    } else if (ui->view == VIEW_ARTIST_DETAIL) {
        double y0 = TOPBAR_H - ui->scroll_y;
        double hx = mx + 22 + 86 + 20;
        double ay = y0 + 79.0;
        if (btn == BTN_LEFT && pt_in(x, y, hx, ay, 80, 26) && ui->view_tracks.count > 0) {
            char curi[96];
            snprintf(curi, sizeof(curi), "spotify:artist:%s", ui->view_id);
            ipc_play_context(ui->ipc, curi, &ui->view_tracks, 0);
            return;
        }
        if (btn == BTN_LEFT && pt_in(x, y, hx + 88, ay, 30, 26) && ui->view_tracks.count > 0) {
            char curi[96];
            snprintf(curi, sizeof(curi), "spotify:artist:%s", ui->view_id);
            ipc_set_shuffle(ui->ipc, true);
            ipc_play_context_shuffled(ui->ipc, curi, &ui->view_tracks);
            return;
        }
        if (btn == BTN_LEFT && ui->view_artist.id[0] && pt_in(x, y, hx + 124, ay, 30, 26)) {
            api_toggle_follow_artist(ui->api, &ui->view_artist, !ui->view_artist.followed);
            return;
        }
        double cur_y = y0 + CTX_HDR_H + 14.0;
        if (ui->view_tracks.count > 0) {
            cur_y += 18.0;
            size_t vis_n = ui->view_tracks.count > 10 ? 10 : ui->view_tracks.count;
            if (y >= cur_y && y < cur_y + vis_n * ROW_H) {
                int r = (int)((y - cur_y) / ROW_H);
                if (r >= 0 && (size_t)r < vis_n) {
                    const Track *t = &ui->view_tracks.items[r];
                    double ry = cur_y + r * ROW_H;
                    double rcy = ry + ROW_H * 0.5;
                    double tx = mx + 52.0 + 38.0;
                    double c_alb = mx + mw * 0.56;
                    double tmax = fmax(40.0, c_alb - tx - 14.0);
                    double amax = (mx + mw - 76.0) - c_alb - 16.0;
                    double albw = fmin(amax, (double)utf8_glyph_count(t->album) * (11.5 * 0.602) + 2.0);
                    ArtistRef ahit;
                    if (btn == BTN_RIGHT) open_track_menu(ui, t, x, y);
                    else if (fabs(x - (mx + mw - 76.0)) <= 14.0) api_toggle_like(ui->api, t, !t->liked);
                    else if (!is_dbl && y >= rcy && y <= ry + ROW_H &&
                             hit_artist_link(t->artist, t->artist_id, t->artist_parts, t->artist_ids,
                                             tx, tmax, 10.5, x, &ahit)) {
                        nav_load_view(ui, VIEW_ARTIST_DETAIL, ahit.id, ahit.name, true);
                    } else if (!is_dbl && t->album_id[0] && amax > 30.0 &&
                               x >= c_alb && x <= c_alb + albw) {
                        nav_load_view(ui, VIEW_ALBUM_DETAIL, t->album_id, t->album, true);
                    } else if (x < mx + 48.0 || is_dbl) {
                        char curi[96];
                        snprintf(curi, sizeof(curi), "spotify:artist:%s", ui->view_id);
                        ipc_play_context(ui->ipc, curi, &ui->view_tracks, (size_t)r);
                    }
                }
                return;
            }
            cur_y += vis_n * ROW_H + 18.0;
        }
        if (ui->artist_albums.count > 0) {
            handle_album_grid_click(ui, &ui->artist_albums, mx, mw, cur_y + 28.0, x, y, btn);
        }
    } else if (ui->view == VIEW_SEARCH && ui->filter_te.len > 0) {
        double cur_y = TOPBAR_H + 14.0 - ui->scroll_y + 22.0;
        if (ui->search_tracks.count > 0) {
            if (y >= cur_y && y < cur_y + ui->search_tracks.count * ROW_H) {
                int r = (int)((y - cur_y) / ROW_H);
                if (r >= 0 && (size_t)r < ui->search_tracks.count) {
                    const Track *t = &ui->search_tracks.items[r];
                    double ry = cur_y + r * ROW_H;
                    double rcy = ry + ROW_H * 0.5;
                    double tx = mx + 52.0 + 38.0;
                    double c_alb = mx + mw * 0.56;
                    double tmax = fmax(40.0, c_alb - tx - 14.0);
                    double amax = (mx + mw - 76.0) - c_alb - 16.0;
                    double albw = fmin(amax, (double)utf8_glyph_count(t->album) * (11.5 * 0.602) + 2.0);
                    ArtistRef ahit;
                    if (btn == BTN_RIGHT) open_track_menu(ui, t, x, y);
                    else if (fabs(x - (mx + mw - 76.0)) <= 14.0) api_toggle_like(ui->api, t, !t->liked);
                    else if (!is_dbl && y >= rcy && y <= ry + ROW_H &&
                             hit_artist_link(t->artist, t->artist_id, t->artist_parts, t->artist_ids,
                                             tx, tmax, 10.5, x, &ahit)) {
                        nav_load_view(ui, VIEW_ARTIST_DETAIL, ahit.id, ahit.name, true);
                    } else if (!is_dbl && t->album_id[0] && amax > 30.0 &&
                               x >= c_alb && x <= c_alb + albw) {
                        nav_load_view(ui, VIEW_ALBUM_DETAIL, t->album_id, t->album, true);
                    } else if (x < mx + 48.0 || is_dbl) ipc_play_context(ui->ipc, "", &ui->search_tracks, (size_t)r);
                }
                return;
            }
            cur_y += ui->search_tracks.count * ROW_H + 10.0;
            if (ui->search_is_remote && ui->search_has_more) {
                if (btn == BTN_LEFT && pt_in(x, y, mx + 22, cur_y, 108, 26)) {
                    api_search(ui->api, ui->filter_te.buf, ui->search_offset + 10);
                    return;
                }
                cur_y += 38.0;
            }
        } else {
            cur_y += 36.0;
        }
        if (ui->search_albums.count > 0) {
            double gh = 0;
            double pad = 18.0, gap = 14.0;
            int cols = (int)((mw - pad * 2 + gap) / (152.0 + gap));
            if (cols < 2) cols = 2;
            double tile_w = floor((mw - pad * 2 - gap * (cols - 1)) / cols);
            double tile_h = (tile_w - 16.0) + 48.0;
            int rows = ((int)ui->search_albums.count + cols - 1) / cols;
            gh = rows * (tile_h + 10.0) + 16.0;
            if (y >= cur_y + 34.0 && y < cur_y + 34.0 + gh) {
                handle_album_grid_click(ui, &ui->search_albums, mx, mw, cur_y + 34.0, x, y, btn);
                return;
            }
            cur_y += 34.0 + gh;
        }
        if (ui->search_artists.count > 0) {
            cur_y += 32.0;
            if (btn == BTN_LEFT && y >= cur_y && y < cur_y + ui->search_artists.count * 40.0) {
                int r = (int)((y - cur_y) / 40.0);
                if (r >= 0 && (size_t)r < ui->search_artists.count) {
                    nav_load_view(ui, VIEW_ARTIST_DETAIL, ui->search_artists.items[r].id,
                                  ui->search_artists.items[r].name, true);
                }
                return;
            }
            cur_y += ui->search_artists.count * 40.0 + 14.0;
        }
        if (ui->search_playlists.count > 0) {
            cur_y += 32.0;
            if (btn == BTN_LEFT && y >= cur_y && y < cur_y + ui->search_playlists.count * 40.0) {
                int r = (int)((y - cur_y) / 40.0);
                if (r >= 0 && (size_t)r < ui->search_playlists.count) {
                    ui->view_playlist = ui->search_playlists.items[r];
                    nav_load_view(ui, VIEW_PLAYLIST, ui->search_playlists.items[r].id,
                                  ui->search_playlists.items[r].name, true);
                }
                return;
            }
        }
    } else if (ui->view == VIEW_QUEUE) {
        double cur_y = TOPBAR_H + 14.0 - ui->scroll_y;
        if (btn == BTN_LEFT && ui->player.user_queue_len > 0 && pt_in(x, y, mx + mw - 120, cur_y - 4, 102, 24)) {
            if (!ui->confirm_clear_queue) {
                ui->confirm_clear_queue = true;
                wl_win_request_redraw(win);
            } else {
                ui->confirm_clear_queue = false;
                ipc_cmd_simple(ui->ipc, "queue_clear");
            }
            return;
        }
        ui->confirm_clear_queue = false;
        double np_y = cur_y + 24.0;
        if (btn == BTN_RIGHT && ui->player.has_track && y >= np_y && y < np_y + 48.0) {
            open_track_menu(ui, &ui->player.current, x, y);
            return;
        }
        if (btn == BTN_LEFT && ui->player.has_track && y >= np_y && y < np_y + 48.0) {
            double tmax = fmax(80.0, mw - 180.0);
            double tw = ui->queue_np_title_w > 0.0 ? ui->queue_np_title_w : tmax;
            if ((pt_in(x, y, mx + 44, np_y + 7, 28, 28) || pt_in(x, y, mx + 84, np_y + 4, tw, 18)) &&
                ui->player.current.album_id[0]) {
                nav_load_view(ui, VIEW_ALBUM_DETAIL, ui->player.current.album_id, ui->player.current.album, true);
                return;
            }
            if (y >= np_y + 21 && y <= np_y + 42) {
                ArtistRef hit;
                if (hit_artist_link(ui->player.current.artist, ui->player.current.artist_id,
                                    ui->player.current.artist_parts, ui->player.current.artist_ids,
                                    mx + 84, tmax, 10.5, x, &hit)) {
                    nav_load_view(ui, VIEW_ARTIST_DETAIL, hit.id, hit.name, true);
                    return;
                }
            }
        }
        cur_y += 24.0 + (ui->player.has_track ? 48.0 : 40.0) + 14.0 + 22.0;
        if (y >= cur_y && ui->player.up_next_count > 0) {
            int r = (int)((y - cur_y) / ROW_H);
            if (r >= 0 && (size_t)r < ui->player.up_next_count) {
                if (btn == BTN_RIGHT) {
                    open_track_menu(ui, &ui->player.up_next[r].track, x, y);
                } else if (btn == BTN_LEFT) {
                    if (fabs(x - (mx + mw - 26)) <= 12.0) {
                        ipc_queue_index(ui->ipc, "queue_remove", (size_t)r);
                    } else {
                        ipc_queue_index(ui->ipc, "queue_jump", (size_t)r);
                    }
                }
            }
        }
    } else if (ui->view == VIEW_LYRICS && btn == BTN_LEFT && ui->player.has_track) {
        double hdr_y = TOPBAR_H;
        double body_top = TOPBAR_H + LYRICS_HDR_H;
        if (y < body_top) {
            double hx = mx + 82.0;
            double right_w = (ui->lyrics.synced && ui->lyrics_user_scrolled) ? 210.0 : 145.0;
            double tmax = fmax(80.0, mw - (hx - mx) - right_w);
            double tw = ui->lyrics_hdr_title_w > 0.0 ? ui->lyrics_hdr_title_w : tmax;
            if ((pt_in(x, y, mx + 22.0, hdr_y + 14.0, 46.0, 46.0) ||
                 pt_in(x, y, hx, hdr_y + 14.0, tw, 22.0)) &&
                ui->player.current.album_id[0]) {
                nav_load_view(ui, VIEW_ALBUM_DETAIL, ui->player.current.album_id, ui->player.current.album, true);
                return;
            }
            if (y >= hdr_y + 37.0 && y <= hdr_y + 58.0) {
                ArtistRef hit;
                if (hit_artist_link(ui->player.current.artist, ui->player.current.artist_id,
                                    ui->player.current.artist_parts, ui->player.current.artist_ids,
                                    hx, tmax, 11.5, x, &hit)) {
                    nav_load_view(ui, VIEW_ARTIST_DETAIL, hit.id, hit.name, true);
                    return;
                }
            }
            if (ui->lyrics.synced && ui->lyrics_user_scrolled &&
                pt_in(x, y, mx + mw - 22.0 - 58.0, hdr_y + 24.0, 58.0, 26.0)) {
                ui->lyrics_user_scrolled = false;
                ui->lyrics_last_active = -2;
                wl_win_request_redraw(win);
                return;
            }
        } else if (ui->lyrics.synced && ui->lyrics.count > 0 && ui->lyrics_line_y && ui->lyrics_line_h) {
            for (size_t i = 0; i < ui->lyrics.count && i < ui->lyrics_layout_cap; i++) {
                if (!ui->lyrics.lines[i].text[0]) continue;
                double ly = body_top + ui->lyrics_line_y[i] - ui->scroll_y;
                double lh = ui->lyrics_line_h[i];
                if (pt_in(x, y, ui->lyrics_col_x - 10.0, ly - 5.0, ui->lyrics_col_w + 20.0, lh + 10.0)) {
                    uint32_t pos = ui->lyrics.lines[i].start_ms;
                    ui->player.position_ms = pos;
                    ui->player.timestamp_ms = now_mono_ms();
                    ipc_seek(ui->ipc, pos);
                    ui->lyrics_user_scrolled = false;
                    ui->lyrics_last_active = -2;
                    wl_win_request_redraw(win);
                    return;
                }
            }
        }
    }
}

static void on_scroll(WlWin *win, double x, double y, double dy, bool is_tp, bool ctrl, void *ud) {
    (void)ctrl;
    AppUi *ui = ud;
    double step = is_tp ? dy * 1.4 : dy * 4.2;

    /* Scroll inside cascading Add-to-Playlist submenu when > 12 owned playlists */
    if (ui->overlay == OV_TRACK_MENU && ui->menu_sub_kind == SUB_PLAYLIST) {
        int total_owned = 0;
        for (size_t i = 0; i < ui->playlists.count; i++)
            if (ui->playlists.items[i].owned) total_owned++;
        int max_sc = total_owned > 12 ? (total_owned - 12) : 0;
        if (max_sc > 0) {
            ui->menu_sub_scroll += (dy > 0 ? 1 : -1);
            if (ui->menu_sub_scroll < 0) ui->menu_sub_scroll = 0;
            if (ui->menu_sub_scroll > max_sc) ui->menu_sub_scroll = max_sc;
            wl_win_request_redraw(win);
        }
        return;
    }

    /* Scroll over bottom volume slider adjusts volume smoothly */
    if (y >= ui->lh - PLAYER_H && x > ui->lw - 160.0) {
        int nv = (int)ui->player.volume + (dy < 0 ? 5 : -5);
        if (nv < 0) nv = 0;
        if (nv > 100) nv = 100;
        if (nv != ui->player.volume) {
            ui->player.volume = (uint8_t)nv;
            ipc_set_volume(ui->ipc, ui->player.volume);
            wl_win_request_redraw(win);
        }
        return;
    }

    if (x < ui->sidebar_w) {
        ui->sb_scroll_y += step;
        if (ui->sb_scroll_y < 0.0) ui->sb_scroll_y = 0.0;
        wl_win_request_redraw(win);
        return;
    }

    if (ui->view == VIEW_LYRICS && ui->lyrics.synced) {
        ui->lyrics_user_scrolled = true;
    }

    ui->target_scroll_y += step;
    if (ui->target_scroll_y < 0.0) ui->target_scroll_y = 0.0;
    if (ui->target_scroll_y > ui->max_scroll_y) ui->target_scroll_y = ui->max_scroll_y;
    if (is_tp) {
        ui->scroll_y = ui->target_scroll_y;
        wl_win_request_redraw(win);
    } else {
        wl_win_set_animating(win, true);
    }
}

static void trigger_local_search(AppUi *ui) {
    ui->search_is_remote = false;
    ui->search_has_more = false;
    ui->search_offset = 0;
    str_copy(ui->last_search_query, sizeof(ui->last_search_query), ui->filter_te.buf);
    if (ui->view == VIEW_SEARCH && ui->hist_pos >= 0 && ui->hist_pos < ui->hist_count) {
        str_copy(ui->hist[ui->hist_pos].query, sizeof(ui->hist[ui->hist_pos].query), ui->filter_te.buf);
    }
    db_search_local(ui->db, ui->filter_te.buf,
                    &ui->search_tracks, &ui->search_albums,
                    &ui->search_artists, &ui->search_playlists);
    ui->search_debounce_pending = (ui->filter_te.len >= 2);
    ui->search_edit_ms = now_mono_ms();
}

static void on_key(WlWin *win, xkb_keysym_t sym, const char *utf8,
                   bool ctrl, bool shift, bool alt, void *ud) {
    AppUi *ui = ud;

    /* New / Rename Playlist modal */
    if (ui->overlay == OV_NEW_PLAYLIST || ui->overlay == OV_RENAME_PLAYLIST) {
        bool is_ren = (ui->overlay == OV_RENAME_PLAYLIST);
        if (sym == XKB_KEY_Escape) { ui->overlay = OV_NONE; wl_win_request_redraw(win); return; }
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            if (ui->new_pl_te.len > 0) {
                if (is_ren) {
                    api_rename_playlist(ui->api, ui->rename_pl_id, ui->new_pl_te.buf);
                    show_toast(ui, "Renaming playlist...", false);
                } else {
                    api_create_playlist(ui->api, ui->new_pl_te.buf);
                    show_toast(ui, "Creating playlist...", false);
                }
            }
            ui->overlay = OV_NONE;
            wl_win_request_redraw(win);
            return;
        }
        if (te_handle_key(&ui->new_pl_te, win, sym, utf8, ctrl, shift, alt))
            wl_win_request_redraw(win);
        return;
    }

    if (ui->overlay == OV_TRACK_MENU || ui->overlay == OV_PLAYLIST_MENU || ui->overlay == OV_SETTINGS) {
        if (sym == XKB_KEY_Escape) {
            ui->overlay = OV_NONE;
            ui->pl_menu_confirm_del = false;
            wl_win_request_redraw(win);
        }
        return;
    }

    /* Filter / Search input focused */
    if (ui->filter_focused) {
        if (sym == XKB_KEY_Escape) {
            ui->filter_focused = false;
            if (ui->view != VIEW_SEARCH) te_clear(&ui->filter_te);
            wl_win_request_redraw(win);
            return;
        }
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            if (ui->filter_te.len > 0) {
                if (ui->view != VIEW_SEARCH) {
                    char qcopy[256];
                    str_copy(qcopy, sizeof(qcopy), ui->filter_te.buf);
                    nav_load_view(ui, VIEW_SEARCH, "", "Search", true);
                    te_set(&ui->filter_te, qcopy);
                }
                ui->search_debounce_pending = false;
                str_copy(ui->last_search_query, sizeof(ui->last_search_query), ui->filter_te.buf);
                if (ui->hist_pos >= 0 && ui->hist_pos < ui->hist_count) {
                    str_copy(ui->hist[ui->hist_pos].query, sizeof(ui->hist[ui->hist_pos].query), ui->filter_te.buf);
                }
                api_search(ui->api, ui->filter_te.buf, 0);
            }
            wl_win_request_redraw(win);
            return;
        }
        if (te_handle_key(&ui->filter_te, win, sym, utf8, ctrl, shift, alt)) {
            ui->scroll_y = ui->target_scroll_y = 0.0;
            if (ui->view == VIEW_SEARCH) trigger_local_search(ui);
            wl_win_request_redraw(win);
            return;
        }
    }

    /* Global navigation & playback shortcuts */
    if (alt && sym == XKB_KEY_Left)  { nav_back(ui); return; }
    if (alt && sym == XKB_KEY_Right) { nav_forward(ui); return; }
    if (!ctrl && !alt && !shift && (sym == XKB_KEY_Left || sym == XKB_KEY_Right) && ui->player.has_track) {
        uint32_t cur = player_state_live_pos_ms(&ui->player);
        uint32_t dur = ui->player.current.duration_ms;
        uint32_t next;
        if (sym == XKB_KEY_Left) next = cur > 5000U ? cur - 5000U : 0U;
        else next = (dur > 0 && cur + 5000U > dur) ? dur : cur + 5000U;
        ui->player.position_ms = next;
        ui->player.timestamp_ms = now_mono_ms();
        ipc_seek(ui->ipc, next);
        wl_win_request_redraw(win);
        return;
    }
    if (ctrl && (sym == XKB_KEY_f || sym == XKB_KEY_F)) {
        ui->filter_focused = true;
        te_select_all(&ui->filter_te);
        wl_win_request_redraw(win);
        return;
    }
    if (ctrl && (sym == XKB_KEY_r || sym == XKB_KEY_R)) {
        api_sync_library(ui->api, true);
        show_toast(ui, "Syncing Spotify library...", false);
        return;
    }
    if (ctrl && (sym == XKB_KEY_q || sym == XKB_KEY_Q)) {
        wl_win_close(win);
        return;
    }

    if (sym == XKB_KEY_slash) {
        if (ui->view != VIEW_SEARCH) nav_load_view(ui, VIEW_SEARCH, "", "Search", true);
        ui->filter_focused = true;
        wl_win_request_redraw(win);
        return;
    }
    if (sym == XKB_KEY_space) { ipc_cmd_simple(ui->ipc, "toggle"); return; }
    if ((sym == XKB_KEY_s || sym == XKB_KEY_S) && !ctrl && !alt) {
        ipc_set_shuffle(ui->ipc, !ui->player.shuffle);
        return;
    }
    if ((sym == XKB_KEY_r || sym == XKB_KEY_R) && !ctrl && !alt) {
        RepeatKind nr = (ui->player.repeat == REP_OFF) ? REP_CONTEXT
                      : (ui->player.repeat == REP_CONTEXT) ? REP_TRACK : REP_OFF;
        ipc_set_repeat(ui->ipc, nr);
        return;
    }
    if ((sym == XKB_KEY_m || sym == XKB_KEY_M) && !ctrl && !alt) {
        if (ui->player.volume > 0) {
            ui->pre_mute_vol = ui->player.volume;
            ui->player.volume = 0;
        } else {
            ui->player.volume = ui->pre_mute_vol > 0 ? ui->pre_mute_vol : 80;
        }
        ipc_set_volume(ui->ipc, ui->player.volume);
        wl_win_request_redraw(win);
        return;
    }
    if (sym == XKB_KEY_y && !ctrl && !alt) {
        if (ui->view == VIEW_LYRICS) nav_back(ui);
        else if (lyrics_btn_available(ui)) nav_load_view(ui, VIEW_LYRICS, "", "Lyrics", true);
        return;
    }
    if (sym == XKB_KEY_n && shift) { ipc_cmd_simple(ui->ipc, "next"); return; }
    if (sym == XKB_KEY_p && shift) { ipc_cmd_simple(ui->ipc, "prev"); return; }
    if (sym == XKB_KEY_plus || sym == XKB_KEY_equal) {
        uint8_t nv = ui->player.volume + 5 > 100 ? 100 : (uint8_t)(ui->player.volume + 5);
        ui->player.volume = nv;
        ipc_set_volume(ui->ipc, nv);
        wl_win_request_redraw(win);
        return;
    }
    if (sym == XKB_KEY_minus) {
        uint8_t nv = ui->player.volume < 5 ? 0 : (uint8_t)(ui->player.volume - 5);
        ui->player.volume = nv;
        ipc_set_volume(ui->ipc, nv);
        wl_win_request_redraw(win);
        return;
    }

    /* Tracklist keyboard navigation (j/k, Down/Up, Enter, q=queue, l=like) */
    const TrackList *tl = active_raw_tracks(ui);
    if (tl && tl->count > 0) {
        size_t vis_n = 0;
        size_t *vis = build_visible_indices(ui, tl, &vis_n);
        if (vis_n > 0) {
            if (sym == XKB_KEY_Down || sym == XKB_KEY_j) {
                ui->sel_idx = (ui->sel_idx + 1 < (int)vis_n) ? ui->sel_idx + 1 : (int)vis_n - 1;
                double rh = (ui->view == VIEW_ALBUM_DETAIL) ? COMPACT_ROW_H : ROW_H;
                double item_bot = CTX_HDR_H + COLHDR_H + 4.0 + (ui->sel_idx + 1) * rh;
                double vh = ui->lh - TOPBAR_H - PLAYER_H;
                if (item_bot - ui->target_scroll_y > vh) ui->target_scroll_y = item_bot - vh + 12.0;
                wl_win_set_animating(win, true);
            } else if (sym == XKB_KEY_Up || sym == XKB_KEY_k) {
                ui->sel_idx = ui->sel_idx > 0 ? ui->sel_idx - 1 : 0;
                double rh = (ui->view == VIEW_ALBUM_DETAIL) ? COMPACT_ROW_H : ROW_H;
                double item_top = CTX_HDR_H + COLHDR_H + 4.0 + ui->sel_idx * rh;
                if (item_top < ui->target_scroll_y) ui->target_scroll_y = fmax(0.0, item_top - 12.0);
                wl_win_set_animating(win, true);
            } else if ((sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) &&
                       ui->sel_idx >= 0 && (size_t)ui->sel_idx < vis_n) {
                play_from_active_list(ui, tl, vis, vis_n, (size_t)ui->sel_idx, false);
            } else if ((sym == XKB_KEY_q || sym == XKB_KEY_Q) &&
                       ui->sel_idx >= 0 && (size_t)ui->sel_idx < vis_n) {
                ipc_queue_track(ui->ipc, &tl->items[vis[ui->sel_idx]], false);
                show_toast(ui, "Added to queue", false);
            } else if ((sym == XKB_KEY_l || sym == XKB_KEY_L) && !ctrl && !alt) {
                if (ui->sel_idx >= 0 && (size_t)ui->sel_idx < vis_n) {
                    const Track *t = &tl->items[vis[ui->sel_idx]];
                    api_toggle_like(ui->api, t, !t->liked);
                } else if (ui->player.has_track) {
                    api_toggle_like(ui->api, &ui->player.current, !ui->player.current.liked);
                }
            }
        }
        free(vis);
        return;
    }
    if ((sym == XKB_KEY_l || sym == XKB_KEY_L) && !ctrl && !alt && ui->player.has_track) {
        api_toggle_like(ui->api, &ui->player.current, !ui->player.current.liked);
    }
}

static const WlWinCallbacks g_cbs = {
    .on_draw   = on_draw,
    .on_frame  = on_frame,
    .on_resize = on_resize,
    .on_button = on_button,
    .on_motion = on_motion,
    .on_leave  = on_leave,
    .on_scroll = on_scroll,
    .on_key    = on_key,
};

/* ==================== LIFECYCLE & EVENTS ==================== */

AppUi *ui_create(Auth *auth, SpotDb *db, ApiClient *api, CoverCache *covers, DaemonIpc *ipc) {
    AppUi *ui = calloc(1, sizeof(AppUi));
    if (!ui) return NULL;
    ui->auth = auth;
    ui->db = db;
    ui->api = api;
    ui->covers = covers;
    ui->ipc = ipc;
    ui->sidebar_w = 204.0;
    ui->view_grid = true;
    ui->sel_idx = -1;
    ui->pre_mute_vol = 80;
    ui->player.volume = 80;
    ui->player.settings.bitrate = 320;
    ui->player.settings.normalisation = false;
    ui->player.settings.cache_size_mb = 512;
    ui->player.settings.autoplay = false;
    ui->player.settings.idle_exit_secs = 600;
    ui->mx = -1000.0;
    ui->my = -1000.0;
    renderer_init(&ui->ren);

    reload_db_library(ui);
    nav_load_view(ui, VIEW_LIKED, "", "Liked Songs", true);
    if (auth_has_token(auth)) {
        api_sync_library(api, false);
    }
    return ui;
}

void ui_destroy(AppUi *ui) {
    if (!ui) return;
    track_list_free(&ui->liked);
    album_list_free(&ui->albums);
    artist_list_free(&ui->artists);
    playlist_list_free(&ui->playlists);
    track_list_free(&ui->recent);
    track_list_free(&ui->view_tracks);
    album_list_free(&ui->artist_albums);
    track_list_free(&ui->search_tracks);
    album_list_free(&ui->search_albums);
    artist_list_free(&ui->search_artists);
    playlist_list_free(&ui->search_playlists);
    for (int i = 0; i < ALBUM_CACHE_CAP; i++) track_list_free(&ui->album_cache[i].tracks);
    for (int i = 0; i < ARTIST_CACHE_CAP; i++) {
        track_list_free(&ui->artist_cache[i].tracks);
        album_list_free(&ui->artist_cache[i].albums);
    }
    for (int i = 0; i < RADIO_CACHE_CAP; i++) track_list_free(&ui->radio_cache[i].tracks);
    lyric_doc_free(&ui->lyrics);
    free(ui->lyrics_line_y);
    free(ui->lyrics_line_h);
    player_state_free(&ui->player);
    renderer_destroy(&ui->ren);
    free(ui);
}

void ui_attach_win(AppUi *ui, WlWin *win) { ui->win = win; }
const WlWinCallbacks *ui_callbacks(void) { return &g_cbs; }
PlayerState *ui_player_state(AppUi *ui) { return &ui->player; }

void ui_on_ipc_state(AppUi *ui) {
    if (ui->player.has_track) {
        ui->player.current.liked = db_is_liked(ui->db, ui->player.current.id);
    }
    ensure_lyrics_for_current(ui);
    if (ui->player.error[0]) {
        show_toast(ui, ui->player.error, true);
        ui->player.error[0] = '\0';
    }
    if (ui->win) wl_win_request_redraw(ui->win);
}

void ui_on_ipc_meta(AppUi *ui, IpcMetaEvent *ev) {
    if (!ui || !ev) return;
    switch (ev->kind) {
    case IPC_META_ARTIST: {
        Artist art = {0};
        str_copy(art.id, sizeof(art.id), ev->id);
        str_copy(art.name, sizeof(art.name), ev->title);
        str_copy(art.cover_url, sizeof(art.cover_url), ev->cover_url);
        art.followed = db_is_artist_followed(ui->db, ev->id);
        db_mark_liked_flags(ui->db, &ev->tracks);
        for (size_t i = 0; i < ev->albums.count; i++)
            ev->albums.items[i].saved = db_is_album_saved(ui->db, ev->albums.items[i].id);
        artist_cache_put(ui, &art, &ev->tracks, &ev->albums, true);

        if (ui->view == VIEW_ARTIST_DETAIL && strcmp(ui->view_id, ev->id) == 0) {
            ui->artist_daemon_loaded = true;
            ui->view_artist.followed = art.followed;
            if (ev->title[0]) {
                str_copy(ui->view_artist.name, sizeof(ui->view_artist.name), ev->title);
                str_copy(ui->view_title, sizeof(ui->view_title), ev->title);
            }
            if (ev->cover_url[0]) {
                str_copy(ui->view_artist.cover_url, sizeof(ui->view_artist.cover_url), ev->cover_url);
            }
            track_list_free(&ui->view_tracks);
            ui->view_tracks = ev->tracks;
            memset(&ev->tracks, 0, sizeof(ev->tracks));

            album_list_free(&ui->artist_albums);
            ui->artist_albums = ev->albums;
            memset(&ev->albums, 0, sizeof(ev->albums));
        }
        break;
    }
    case IPC_META_RADIO: {
        const char *cov = (ev->tracks.count > 0) ? ev->tracks.items[0].cover_url : "";
        db_mark_liked_flags(ui->db, &ev->tracks);
        radio_cache_put(ui, ev->id, ev->uri, ev->title, cov, &ev->tracks);
        if (ui->view == VIEW_RADIO && strcmp(ui->view_id, ev->id) == 0) {
            ui->radio_loading = false;
            if (ev->uri[0]) str_copy(ui->radio_uri, sizeof(ui->radio_uri), ev->uri);
            if (ev->title[0]) str_copy(ui->view_title, sizeof(ui->view_title), ev->title);
            track_list_free(&ui->view_tracks);
            ui->view_tracks = ev->tracks;
            memset(&ev->tracks, 0, sizeof(ev->tracks));
            if (cov[0]) str_copy(ui->view_cover, sizeof(ui->view_cover), cov);
        }
        break;
    }
    case IPC_META_LYRICS:
        if (strcmp(ui->lyrics_track_id, ev->id) == 0) {
            if (ev->ok && ev->lyrics.count > 0) {
                db_save_lyrics(ui->db, &ev->lyrics);
                lyric_doc_free(&ui->lyrics);
                ui->lyrics = ev->lyrics;
                memset(&ev->lyrics, 0, sizeof(ev->lyrics));
                ui->lyrics_loading = false;
                ui->lyrics_last_active = -2;
            } else if (ui->player.has_track && strcmp(ui->player.current.id, ev->id) == 0) {
                /* Silent automatic fallback to LRCLIB when Spotify has no lyrics */
                api_fetch_lyrics(ui->api, &ui->player.current);
            } else {
                ui->lyrics_loading = false;
            }
        }
        break;
    case IPC_META_ERROR:
        if (ui->view == VIEW_RADIO) ui->radio_loading = false;
        if (ui->view == VIEW_ARTIST_DETAIL && !ui->artist_daemon_loaded && !ui->artist_fallback_tried) {
            /* Graceful fallback to Web API only when daemon artist fetch fails */
            ui->artist_fallback_tried = true;
            api_fetch_artist(ui->api, ui->view_id);
        } else if (ev->error[0]) {
            show_toast(ui, ev->error, true);
        }
        break;
    default:
        break;
    }
    if (ui->win) wl_win_request_redraw(ui->win);
}

void ui_on_api_event(AppUi *ui, ApiEvent *ev) {
    switch (ev->kind) {
    case API_EV_LIBRARY_SYNCED:
        reload_db_library(ui);
        if (ui->view == VIEW_LIKED && ui->liked.count > 0)
            str_copy(ui->view_cover, sizeof(ui->view_cover), ui->liked.items[0].cover_url);
        malloc_trim(0);
        break;
    case API_EV_PLAYLIST_TRACKS:
        if (ui->pending_pl_play_id[0] && strcmp(ui->pending_pl_play_id, ev->id) == 0) {
            ui->pending_pl_play_id[0] = '\0';
            if (ev->tracks.count > 0) {
                char curi[96];
                snprintf(curi, sizeof(curi), "spotify:playlist:%s", ev->id);
                if (ui->pending_pl_shuffle) {
                    ipc_set_shuffle(ui->ipc, true);
                    ipc_play_context_shuffled(ui->ipc, curi, &ev->tracks);
                } else {
                    ipc_play_context(ui->ipc, curi, &ev->tracks, 0);
                }
            }
        }
        if (ui->view == VIEW_PLAYLIST && strcmp(ui->view_id, ev->id) == 0) {
            if (ev->playlist.id[0]) {
                ui->view_playlist = ev->playlist;
                if (ev->playlist.name[0]) str_copy(ui->view_title, sizeof(ui->view_title), ev->playlist.name);
                if (ev->playlist.cover_url[0]) str_copy(ui->view_cover, sizeof(ui->view_cover), ev->playlist.cover_url);
            }
            track_list_free(&ui->view_tracks);
            ui->view_tracks = ev->tracks;
            memset(&ev->tracks, 0, sizeof(ev->tracks));
        }
        break;
    case API_EV_ALBUM_DETAIL:
        album_cache_put(ui, &ev->album, &ev->tracks);
        if (ui->view == VIEW_ALBUM_DETAIL && strcmp(ui->view_id, ev->id) == 0) {
            ui->view_album = ev->album;
            str_copy(ui->view_title, sizeof(ui->view_title), ev->album.name);
            track_list_free(&ui->view_tracks);
            ui->view_tracks = ev->tracks;
            memset(&ev->tracks, 0, sizeof(ev->tracks));
        }
        break;
    case API_EV_ALBUM_PLAY:
        album_cache_put(ui, &ev->album, &ev->tracks);
        if (ev->tracks.count > 0) {
            char curi[96];
            snprintf(curi, sizeof(curi), "spotify:album:%s", ev->id);
            ipc_play_context(ui->ipc, curi, &ev->tracks, 0);
        }
        break;
    case API_EV_ARTIST_DETAIL:
        ev->artist.followed = db_is_artist_followed(ui->db, ev->id);
        artist_cache_put(ui, &ev->artist, &ev->tracks, &ev->albums, false);
        if (ui->view == VIEW_ARTIST_DETAIL && strcmp(ui->view_id, ev->id) == 0) {
            if (ui->artist_daemon_loaded) {
                if (!ui->view_artist.cover_url[0] && ev->artist.cover_url[0]) {
                    str_copy(ui->view_artist.cover_url, sizeof(ui->view_artist.cover_url),
                             ev->artist.cover_url);
                }
            } else {
                ui->view_artist = ev->artist;
                if (ev->artist.name[0]) str_copy(ui->view_title, sizeof(ui->view_title), ev->artist.name);
                track_list_free(&ui->view_tracks);
                ui->view_tracks = ev->tracks;
                memset(&ev->tracks, 0, sizeof(ev->tracks));
                album_list_free(&ui->artist_albums);
                ui->artist_albums = ev->albums;
                memset(&ev->albums, 0, sizeof(ev->albums));
            }
        }
        break;
    case API_EV_SEARCH_RESULTS:
        if (ui->view == VIEW_SEARCH && strcmp(ui->filter_te.buf, ev->title) == 0) {
            str_copy(ui->last_search_query, sizeof(ui->last_search_query), ev->title);
            if (ui->hist_pos >= 0 && ui->hist_pos < ui->hist_count) {
                str_copy(ui->hist[ui->hist_pos].query, sizeof(ui->hist[ui->hist_pos].query), ev->title);
            }
            ui->search_is_remote = true;
            ui->search_has_more = ev->has_more;
            ui->search_offset = ev->offset;
            if (ev->offset == 0) {
                track_list_free(&ui->search_tracks);
                album_list_free(&ui->search_albums);
                artist_list_free(&ui->search_artists);
                playlist_list_free(&ui->search_playlists);
                ui->search_tracks = ev->tracks;       memset(&ev->tracks, 0, sizeof(ev->tracks));
                ui->search_albums = ev->albums;       memset(&ev->albums, 0, sizeof(ev->albums));
                ui->search_artists = ev->artists;     memset(&ev->artists, 0, sizeof(ev->artists));
                ui->search_playlists = ev->playlists; memset(&ev->playlists, 0, sizeof(ev->playlists));
            } else {
                for (size_t i = 0; i < ev->tracks.count; i++)
                    track_list_push(&ui->search_tracks, &ev->tracks.items[i]);
            }
        }
        break;
    case API_EV_LIKE_UPDATED:
        if (ev->ok) {
            db_load_liked(ui->db, &ui->liked);
            for (size_t i = 0; i < ui->view_tracks.count; i++)
                if (strcmp(ui->view_tracks.items[i].id, ev->id) == 0) ui->view_tracks.items[i].liked = ev->flag;
            for (size_t i = 0; i < ui->search_tracks.count; i++)
                if (strcmp(ui->search_tracks.items[i].id, ev->id) == 0) ui->search_tracks.items[i].liked = ev->flag;
            for (size_t i = 0; i < ui->recent.count; i++)
                if (strcmp(ui->recent.items[i].id, ev->id) == 0) ui->recent.items[i].liked = ev->flag;
            for (int c = 0; c < ALBUM_CACHE_CAP; c++)
                for (size_t i = 0; i < ui->album_cache[c].tracks.count; i++)
                    if (strcmp(ui->album_cache[c].tracks.items[i].id, ev->id) == 0)
                        ui->album_cache[c].tracks.items[i].liked = ev->flag;
            for (int c = 0; c < ARTIST_CACHE_CAP; c++)
                for (size_t i = 0; i < ui->artist_cache[c].tracks.count; i++)
                    if (strcmp(ui->artist_cache[c].tracks.items[i].id, ev->id) == 0)
                        ui->artist_cache[c].tracks.items[i].liked = ev->flag;
            for (int c = 0; c < RADIO_CACHE_CAP; c++)
                for (size_t i = 0; i < ui->radio_cache[c].tracks.count; i++)
                    if (strcmp(ui->radio_cache[c].tracks.items[i].id, ev->id) == 0)
                        ui->radio_cache[c].tracks.items[i].liked = ev->flag;
            if (ui->player.has_track && strcmp(ui->player.current.id, ev->id) == 0)
                ui->player.current.liked = ev->flag;
        }
        break;
    case API_EV_ALBUM_SAVED_UPDATED:
        if (ev->ok) {
            db_load_albums(ui->db, &ui->albums);
            if (ui->view == VIEW_ALBUM_DETAIL && strcmp(ui->view_album.id, ev->id) == 0)
                ui->view_album.saved = ev->flag;
            for (int c = 0; c < ALBUM_CACHE_CAP; c++)
                if (strcmp(ui->album_cache[c].id, ev->id) == 0) ui->album_cache[c].album.saved = ev->flag;
            show_toast(ui, ev->flag ? "Saved album" : "Removed album", false);
        }
        break;
    case API_EV_ARTIST_FOLLOW_UPDATED:
        if (ev->ok) {
            db_load_artists(ui->db, &ui->artists);
            if (ui->view == VIEW_ARTIST_DETAIL && strcmp(ui->view_artist.id, ev->id) == 0)
                ui->view_artist.followed = ev->flag;
            for (int c = 0; c < ARTIST_CACHE_CAP; c++)
                if (strcmp(ui->artist_cache[c].id, ev->id) == 0) ui->artist_cache[c].artist.followed = ev->flag;
            show_toast(ui, ev->flag ? "Followed artist" : "Unfollowed artist", false);
        }
        break;
    case API_EV_PLAYLIST_FOLLOW_UPDATED:
        if (ev->ok) {
            db_load_playlists(ui->db, &ui->playlists);
            if (ui->view == VIEW_PLAYLIST && strcmp(ui->view_id, ev->id) == 0) {
                ui->view_playlist_saved = ev->flag;
                if (!ev->flag && ui->view_playlist.owned) {
                    nav_load_view(ui, VIEW_LIKED, "", "Liked Songs", false);
                }
            }
            show_toast(ui, ev->flag ? "Saved playlist" : "Removed playlist", false);
        }
        break;
    case API_EV_PLAYLIST_RENAMED:
        if (ev->ok) {
            db_load_playlists(ui->db, &ui->playlists);
            if (ui->view == VIEW_PLAYLIST && strcmp(ui->view_id, ev->id) == 0) {
                str_copy(ui->view_title, sizeof(ui->view_title), ev->title);
                str_copy(ui->view_playlist.name, sizeof(ui->view_playlist.name), ev->title);
            }
            show_toast(ui, "Playlist renamed", false);
        }
        break;
    case API_EV_PLAYLIST_MODIFIED:
        if (ev->ok && ui->view == VIEW_PLAYLIST && strcmp(ui->view_id, ev->id) == 0) {
            api_fetch_playlist_tracks(ui->api, ev->id, "", true);
        }
        break;
    case API_EV_PLAYLIST_CREATED:
        if (ev->ok) {
            api_sync_library(ui->api, true);
            show_toast(ui, "Playlist created", false);
        }
        break;
    case API_EV_LYRICS:
        if (strcmp(ui->lyrics_track_id, ev->id) == 0) {
            ui->lyrics_loading = false;
            if (ev->ok && (ev->lyrics.count > 0 || ev->lyrics.instrumental)) {
                lyric_doc_free(&ui->lyrics);
                ui->lyrics = ev->lyrics;
                memset(&ev->lyrics, 0, sizeof(ev->lyrics));
                ui->lyrics_last_active = -2;
            }
        }
        break;
    case API_EV_AUTH_DONE:
        if (ev->ok) {
            show_toast(ui, "Signed in to Spotify", false);
            api_sync_library(ui->api, true);
        } else {
            show_toast(ui, ev->message[0] ? ev->message : "Login failed", true);
        }
        break;
    case API_EV_ERROR:
        show_toast(ui, ev->message, true);
        break;
    default:
        break;
    }
    if (ui->win) wl_win_request_redraw(ui->win);
}

void ui_on_covers_ready(AppUi *ui) {
    if (ui->win) wl_win_request_redraw(ui->win);
}

void ui_on_timer_tick(AppUi *ui) {
    uint64_t now = now_mono_ms();
    if (ui->search_debounce_pending && now >= ui->search_edit_ms + 350ULL) {
        ui->search_debounce_pending = false;
        if (ui->view == VIEW_SEARCH && ui->filter_te.len >= 2) {
            api_search(ui->api, ui->filter_te.buf, 0);
        }
    }
    if (ui->lyrics_fetch_pending && ui->lyrics_defer_until_ms > 0 && now >= ui->lyrics_defer_until_ms) {
        ui->lyrics_fetch_pending = false;
        ui->lyrics_defer_until_ms = 0;
        if (ui->lyrics_track_id[0]) {
            ipc_get_lyrics(ui->ipc, ui->lyrics_track_id);
        }
    }
    if (ui->toast[0] && now >= ui->toast_until_ms) {
        ui->toast[0] = '\0';
    }
    if (ui->win) wl_win_request_redraw(ui->win);
}

int ui_desired_timer_ms(const AppUi *ui) {
    int best = 0;
    if (ui->search_debounce_pending) best = 200;
    if (ui->lyrics_fetch_pending && ui->lyrics_defer_until_ms > 0) {
        uint64_t now = now_mono_ms();
        int rem = (ui->lyrics_defer_until_ms > now) ? (int)(ui->lyrics_defer_until_ms - now) : 50;
        if (rem < 50) rem = 50;
        if (rem > 700) rem = 700;
        if (best == 0 || rem < best) best = rem;
    }
    if (ui->player.mode == PMODE_PLAYING) {
        int play_ms = 1000;
        if (ui->view == VIEW_LYRICS && ui->lyrics.synced && ui->lyrics.count > 0) {
            int act = lyrics_active_index(ui);
            if (act + 1 < (int)ui->lyrics.count) {
                uint32_t pos = player_state_live_pos_ms(&ui->player);
                uint32_t next_t = ui->lyrics.lines[act + 1].start_ms;
                uint32_t probe = pos + 180U;
                int rem = (next_t > probe) ? (int)(next_t - probe) : 50;
                if (rem < 45) rem = 45;
                if (rem > 1000) rem = 1000;
                play_ms = rem;
            }
        }
        if (best == 0 || play_ms < best) best = play_ms;
    }
    if (ui->toast[0] && now_mono_ms() < ui->toast_until_ms) {
        if (best == 0 || 500 < best) best = 500;
    }
    return best; /* 0 wakeups when paused/idle! */
}
