#ifndef WLPLAY_STEAM_H
#define WLPLAY_STEAM_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

typedef enum {
    LAUNCH_STEAM_SILENT = 0,
    LAUNCH_DIRECT = 1,
} LaunchMode;

typedef enum {
    SORT_RECENT = 0,
    SORT_NAME,
    SORT_PLAYTIME,
    SORT_SIZE,
} SortMode;

typedef struct {
    char name[128];
    char compat_id[128];
    char dir[PATH_MAX];
    char proton_bin[PATH_MAX];
    bool is_custom;
} ProtonTool;

typedef struct {
    uint32_t appid;
    char id_str[64];
    char name[192];
    char developer[128];
    char oslist[64];

    bool is_nonsteam;
    bool from_steam_shortcuts;
    bool is_installed;
    bool is_hidden;
    bool is_favorite;
    bool is_linux_native;

    char install_dir[PATH_MAX];
    char exe_linux[256];
    char args_linux[256];
    char wd_linux[256];
    char exe_win[256];
    char args_win[256];
    char wd_win[256];

    char nonsteam_exe[PATH_MAX];
    char nonsteam_workdir[PATH_MAX];
    char nonsteam_prefix[PATH_MAX];

    char cover_path[PATH_MAX];
    char header_path[PATH_MAX];

    uint64_t size_on_disk;
    uint32_t playtime_min;
    int64_t last_played;

    uint32_t state_flags;
    uint64_t bytes_to_download;
    uint64_t bytes_downloaded;
    uint64_t bytes_to_stage;
    uint64_t bytes_staged;

    int ach_unlocked;
    int ach_total;

    /* Per-game wlplay launch configuration */
    LaunchMode launch_mode;
    char proton_name[128]; /* empty = Auto (global default) */
    bool use_gamemode;
    bool use_mangohud;
    bool use_gamescope;
    bool auto_close_steam;
    bool has_override;
    char launch_args[512];

    /* Live runtime state */
    bool is_running;
    bool is_downloading;
    bool is_queued;
    bool update_required;
    double dl_speed_bps;
    int dl_eta_sec;
    uint64_t prev_dl_bytes;
    double prev_dl_time;
} Game;

typedef struct {
    char id[64];
    char name[96];
    bool is_steam_cloud;
    uint32_t *appids;
    size_t count;
    size_t cap;
} Collection;

typedef struct {
    char id[64];
    char name[128];
    char desc[256];
    bool achieved;
    int64_t unlocked_at;
    float global_pct;
} Achievement;

typedef struct {
    uint32_t appid;
    uint64_t compatdata_bytes;
    uint64_t shadercache_bytes;
    char compatdata_path[PATH_MAX];
    char shadercache_path[PATH_MAX];
    char cloud_sync_str[64];
    Achievement *achs;
    size_t ach_count;
    int ach_unlocked;
    int ach_total;
} GameDetail;

typedef struct {
    bool auto_close_steam;
    bool default_gamemode;
    bool default_mangohud;
    bool default_gamescope;
    bool keep_in_tray;
    char default_proton[128];
    SortMode sort_mode;
    bool list_view;
    bool low_bloat_applied;
} WlPlayConfig;

typedef struct {
    char steam_root[PATH_MAX - 256];
    char config_dir[PATH_MAX - 256];
    char prefixes_dir[PATH_MAX - 256];

    char steamid64[32];
    uint32_t account_id;
    char account_name[128];
    char persona_name[128];
    char avatar_path[PATH_MAX];

    char runtime_v4_entry[PATH_MAX];
    bool has_gamemode;
    bool has_mangohud;
    bool has_gamescope;

    ProtonTool *protons;
    size_t proton_count;

    char **lib_paths;
    size_t lib_count;

    Game *games;
    size_t game_count;
    size_t game_cap;

    Collection *collections;
    size_t col_count;

    WlPlayConfig config;

    /* Live state */
    bool steam_running;
    uint32_t running_appid;
    pid_t running_direct_pid;
    uint32_t running_direct_appid;
    int active_downloads;
    double total_dl_bps;
    bool steam_low_bloat_verified;
} SteamState;

bool steam_init(SteamState *st);
bool steam_reload(SteamState *st);
void steam_free(SteamState *st);

bool steam_poll_live(SteamState *st);
bool steam_is_process_running(const SteamState *st);

Game *steam_find_game(SteamState *st, uint32_t appid);
bool steam_game_in_collection(const Collection *col, uint32_t appid);

void steam_load_detail(const SteamState *st, const Game *g, GameDetail *out);
void steam_detail_free(GameDetail *d);

bool steam_launch_game(SteamState *st, Game *g, char *err, size_t err_sz);
bool steam_stop_game(SteamState *st, const Game *g, char *err, size_t err_sz);
void steam_uri_action(const SteamState *st, const char *uri, bool silent);
void steam_open_url_browser(const char *url);
void steam_shutdown(void);

bool steam_clear_shadercache(const SteamState *st, const Game *g, uint64_t *freed_bytes);
void steam_open_in_wlfm(const char *path);

bool steam_apply_low_bloat(SteamState *st, char *msg, size_t msg_sz);

/* Non-Steam management & config persistence */
bool steam_add_or_update_nonsteam(SteamState *st, uint32_t edit_appid,
                                  const char *name, const char *exe, const char *workdir,
                                  const char *proton_name, const char *launch_args,
                                  bool use_gamemode, bool use_mangohud, bool use_gamescope,
                                  uint32_t *out_appid);
bool steam_remove_nonsteam(SteamState *st, uint32_t appid);
bool steam_save_config(const SteamState *st);
void steam_toggle_favorite(SteamState *st, Game *g);
bool steam_create_collection(SteamState *st, const char *name);
void steam_toggle_collection(SteamState *st, size_t col_idx, uint32_t appid);

/* Watch helpers shared with watch.c */
bool steam_has_active_downloads(const SteamState *st);
uint32_t steam_read_running_appid_from_log(const SteamState *st);
size_t steam_read_tracked_pids_from_log(const SteamState *st, uint32_t appid, pid_t *out, size_t max_out);

/* Steam cgroup v2 isolation & webhelper freeze/thaw helpers */
int steam_cg_exec(int argc, char **argv);
int steam_freeze_webhelpers(void);
int steam_thaw_webhelpers(void);
bool steam_read_cgroup_path(char *out, size_t cap);

/* Formatting helpers */
void fmt_bytes(uint64_t b, char *out, size_t cap);
void fmt_playtime(uint32_t minutes, char *out, size_t cap);
void fmt_last_played(int64_t epoch, char *out, size_t cap);

#endif
