#define _GNU_SOURCE
#include "steam.h"
#include "vdf.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <libgen.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <yyjson.h>

static void safe_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static double mono_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static bool file_exists(const char *p) {
    struct stat st;
    return p && *p && stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static bool dir_exists(const char *p) {
    struct stat st;
    return p && *p && stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool is_exec_file(const char *p) {
    return file_exists(p) && access(p, X_OK) == 0;
}

static void mkdir_p(const char *path) {
    if (!path || !*path) return;
    char tmp[PATH_MAX];
    safe_copy(tmp, sizeof(tmp), path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

static uint32_t fnv1a_32(const char *s) {
    uint32_t h = 2166136261u;
    while (s && *s) {
        h ^= (uint8_t)*s++;
        h *= 16777619u;
    }
    return h;
}

static void make_slug(const char *name, char *out, size_t cap) {
    size_t w = 0;
    for (size_t i = 0; name && name[i] && w + 1 < cap; i++) {
        unsigned char c = (unsigned char)name[i];
        if (isalnum(c)) out[w++] = (char)tolower(c);
        else if ((c == ' ' || c == '-' || c == '_') && w > 0 && out[w - 1] != '-') out[w++] = '-';
    }
    while (w > 0 && out[w - 1] == '-') w--;
    if (w == 0) safe_copy(out, cap, "game");
    else out[w] = '\0';
}

static bool ends_with_ci(const char *s, const char *suf) {
    if (!s || !suf) return false;
    size_t sl = strlen(s), fl = strlen(suf);
    return sl >= fl && strcasecmp(s + sl - fl, suf) == 0;
}

static void normalize_slashes(char *s) {
    for (; s && *s; s++) {
        if (*s == '\\') *s = '/';
    }
}

static bool path_join2(char *out, size_t cap, const char *a, const char *b) {
    if (!a || !b || !*a || !*b) return false;
    size_t al = strlen(a), bl = strlen(b);
    bool slash = (a[al - 1] == '/');
    size_t need = al + (slash ? 0 : 1) + bl + 1;
    if (need > cap) return false;
    memcpy(out, a, al);
    size_t pos = al;
    if (!slash) out[pos++] = '/';
    memcpy(out + pos, b, bl + 1);
    return true;
}

/* ---------- Formatting Helpers ---------- */

void fmt_bytes(uint64_t b, char *out, size_t cap) {
    if (b == 0) { snprintf(out, cap, "0 B"); return; }
    const char *u[] = { "B", "KiB", "MiB", "GiB", "TiB" };
    double v = (double)b;
    int idx = 0;
    while (v >= 1024.0 && idx < 4) { v /= 1024.0; idx++; }
    if (idx <= 1) snprintf(out, cap, "%.0f %s", v, u[idx]);
    else if (v >= 100.0) snprintf(out, cap, "%.0f %s", v, u[idx]);
    else snprintf(out, cap, "%.1f %s", v, u[idx]);
}

void fmt_playtime(uint32_t minutes, char *out, size_t cap) {
    if (minutes == 0) { snprintf(out, cap, "Never played"); return; }
    if (minutes < 60) { snprintf(out, cap, "%u min", minutes); return; }
    double hrs = (double)minutes / 60.0;
    if (hrs >= 100.0) snprintf(out, cap, "%.0f hrs", hrs);
    else snprintf(out, cap, "%.1f hrs", hrs);
}

void fmt_last_played(int64_t epoch, char *out, size_t cap) {
    if (epoch <= 0) { snprintf(out, cap, "Never"); return; }
    time_t now = time(NULL);
    int64_t diff = (int64_t)now - epoch;
    if (diff < 0) diff = 0;
    if (diff < 3600) { snprintf(out, cap, "Today"); return; }
    if (diff < 86400) { snprintf(out, cap, "%lldh ago", (long long)(diff / 3600)); return; }
    if (diff < 86400 * 2) { snprintf(out, cap, "Yesterday"); return; }
    if (diff < 86400 * 14) { snprintf(out, cap, "%lldd ago", (long long)(diff / 86400)); return; }
    time_t t = (time_t)epoch;
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, cap, "%b %d, %Y", &tm);
}

/* ---------- Game & Collection Helpers ---------- */

Game *steam_find_game(SteamState *st, uint32_t appid) {
    if (!st || appid == 0) return NULL;
    for (size_t i = 0; i < st->game_count; i++) {
        if (st->games[i].appid == appid) return &st->games[i];
    }
    return NULL;
}

static Game *steam_ensure_game(SteamState *st, uint32_t appid) {
    Game *g = steam_find_game(st, appid);
    if (g) return g;
    if (st->game_count == st->game_cap) {
        size_t ncap = st->game_cap ? st->game_cap * 2 : 256;
        Game *na = realloc(st->games, ncap * sizeof(Game));
        if (!na) return NULL;
        st->games = na;
        st->game_cap = ncap;
    }
    g = &st->games[st->game_count++];
    memset(g, 0, sizeof(*g));
    g->appid = appid;
    snprintf(g->id_str, sizeof(g->id_str), "%u", appid);
    g->launch_mode = LAUNCH_STEAM_SILENT;
    g->use_gamemode = st->config.default_gamemode;
    g->use_mangohud = st->config.default_mangohud;
    g->use_gamescope = st->config.default_gamescope;
    g->auto_close_steam = st->config.auto_close_steam;
    return g;
}

bool steam_game_in_collection(const Collection *col, uint32_t appid) {
    if (!col) return false;
    for (size_t i = 0; i < col->count; i++) {
        if (col->appids[i] == appid) return true;
    }
    return false;
}

static void col_add_appid(Collection *col, uint32_t appid) {
    if (!col || appid == 0 || steam_game_in_collection(col, appid)) return;
    if (col->count == col->cap) {
        size_t ncap = col->cap ? col->cap * 2 : 16;
        uint32_t *na = realloc(col->appids, ncap * sizeof(uint32_t));
        if (!na) return;
        col->appids = na;
        col->cap = ncap;
    }
    col->appids[col->count++] = appid;
}

static Collection *ensure_collection(SteamState *st, const char *id, const char *name, bool is_cloud) {
    for (size_t i = 0; i < st->col_count; i++) {
        if (strcmp(st->collections[i].id, id) == 0) return &st->collections[i];
    }
    Collection *na = realloc(st->collections, (st->col_count + 1) * sizeof(Collection));
    if (!na) return NULL;
    st->collections = na;
    Collection *c = &st->collections[st->col_count++];
    memset(c, 0, sizeof(*c));
    safe_copy(c->id, sizeof(c->id), id);
    safe_copy(c->name, sizeof(c->name), name);
    c->is_steam_cloud = is_cloud;
    return c;
}

static void add_lib_path(SteamState *st, const char *path) {
    if (!path || !*path || !dir_exists(path)) return;
    for (size_t i = 0; i < st->lib_count; i++) {
        if (strcmp(st->lib_paths[i], path) == 0) return;
    }
    char **na = realloc(st->lib_paths, (st->lib_count + 1) * sizeof(char *));
    if (!na) return;
    st->lib_paths = na;
    st->lib_paths[st->lib_count++] = strdup(path);
}

static void add_proton(SteamState *st, const char *name, const char *dir, const char *pbin, bool is_custom) {
    for (size_t i = 0; i < st->proton_count; i++) {
        if (strcmp(st->protons[i].dir, dir) == 0) return;
    }
    ProtonTool *na = realloc(st->protons, (st->proton_count + 1) * sizeof(ProtonTool));
    if (!na) return;
    st->protons = na;
    ProtonTool *pt = &st->protons[st->proton_count++];
    memset(pt, 0, sizeof(*pt));
    safe_copy(pt->name, sizeof(pt->name), name);
    safe_copy(pt->dir, sizeof(pt->dir), dir);
    safe_copy(pt->proton_bin, sizeof(pt->proton_bin), pbin);
    pt->is_custom = is_custom;
    if (strcasestr(name, "Experimental")) safe_copy(pt->compat_id, sizeof(pt->compat_id), "proton_experimental");
    else safe_copy(pt->compat_id, sizeof(pt->compat_id), name);
}

static int cmp_protons(const void *a, const void *b) {
    const ProtonTool *pa = a, *pb = b;
    /* Custom GE-Proton first, then highest version descending, then Experimental */
    if (pa->is_custom != pb->is_custom) return pa->is_custom ? -1 : 1;
    bool ea = (strcasestr(pa->name, "Experimental") != NULL);
    bool eb = (strcasestr(pb->name, "Experimental") != NULL);
    if (ea != eb) return ea ? 1 : -1;
    return -strcasecmp(pa->name, pb->name);
}

static void scan_protons_in_dir(SteamState *st, const char *base, bool is_custom) {
    DIR *d = opendir(base);
    if (!d) return;
    struct dirent *de;
    char dir[PATH_MAX], pbin[PATH_MAX];
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (!path_join2(dir, sizeof(dir), base, de->d_name)) continue;
        if (!dir_exists(dir)) continue;
        if (path_join2(pbin, sizeof(pbin), dir, "proton") && is_exec_file(pbin)) {
            add_proton(st, de->d_name, dir, pbin, is_custom);
        }
        /* Check SteamLinuxRuntime_4 or sniper */
        if (strncmp(de->d_name, "SteamLinuxRuntime_4", 19) == 0 ||
            (!st->runtime_v4_entry[0] && strncmp(de->d_name, "SteamLinuxRuntime_sniper", 24) == 0)) {
            char ep[PATH_MAX];
            if (path_join2(ep, sizeof(ep), dir, "_v2-entry-point") && is_exec_file(ep)) {
                if (strncmp(de->d_name, "SteamLinuxRuntime_4", 19) == 0 || !st->runtime_v4_entry[0])
                    safe_copy(st->runtime_v4_entry, sizeof(st->runtime_v4_entry), ep);
            }
        }
    }
    closedir(d);
}

/* ---------- Cover Art Discovery (2-level scan) ---------- */

static void scan_game_art(const SteamState *st, Game *g) {
    if (g->is_nonsteam) return;
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s/appcache/librarycache/%u", st->steam_root, g->appid);
    DIR *d = opendir(dir);
    if (!d) return;

    int best_cover_prio = 0;
    int best_hdr_prio = 0;
    struct dirent *de;
    char sub[PATH_MAX];

    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (!path_join2(sub, sizeof(sub), dir, de->d_name)) continue;
        struct stat sb;
        if (stat(sub, &sb) != 0) continue;

        if (S_ISREG(sb.st_mode)) {
            int cp = 0, hp = 0;
            if (strcmp(de->d_name, "library_capsule.jpg") == 0 || strcmp(de->d_name, "library_600x900.jpg") == 0) cp = 5;
            else if (strcmp(de->d_name, "library_capsule_2x.jpg") == 0 || strcmp(de->d_name, "library_600x900_2x.jpg") == 0) cp = 4;
            else if (strcmp(de->d_name, "header.jpg") == 0) { cp = 2; hp = 4; }
            else if (strcmp(de->d_name, "library_hero.jpg") == 0) hp = 5;

            if (cp > best_cover_prio) { best_cover_prio = cp; safe_copy(g->cover_path, sizeof(g->cover_path), sub); }
            if (hp > best_hdr_prio) { best_hdr_prio = hp; safe_copy(g->header_path, sizeof(g->header_path), sub); }
        } else if (S_ISDIR(sb.st_mode)) {
            DIR *sd = opendir(sub);
            if (!sd) continue;
            struct dirent *sde;
            char fpath[PATH_MAX];
            while ((sde = readdir(sd)) != NULL) {
                if (sde->d_name[0] == '.') continue;
                int cp = 0, hp = 0;
                if (strcmp(sde->d_name, "library_capsule.jpg") == 0 || strcmp(sde->d_name, "library_600x900.jpg") == 0) cp = 5;
                else if (strcmp(sde->d_name, "library_capsule_2x.jpg") == 0 || strcmp(sde->d_name, "library_600x900_2x.jpg") == 0) cp = 4;
                else if (strcmp(sde->d_name, "header.jpg") == 0) { cp = 2; hp = 4; }
                else if (strcmp(sde->d_name, "library_hero.jpg") == 0) hp = 5;
                if ((cp > best_cover_prio || hp > best_hdr_prio) && path_join2(fpath, sizeof(fpath), sub, sde->d_name)) {
                    if (cp > best_cover_prio) { best_cover_prio = cp; safe_copy(g->cover_path, sizeof(g->cover_path), fpath); }
                    if (hp > best_hdr_prio) { best_hdr_prio = hp; safe_copy(g->header_path, sizeof(g->header_path), fpath); }
                }
            }
            closedir(sd);
        }
    }
    closedir(d);
}

/* ---------- Config & Non-Steam JSON Persistence ---------- */

static void load_wlplay_config(SteamState *st) {
    /* Defaults: Auto-close Steam OFF by default for fast ~1s warm launches (changeable in Settings/Detail) */
    st->config.auto_close_steam = false;
    st->config.default_gamemode = st->has_gamemode;
    st->config.default_mangohud = false;
    st->config.default_gamescope = false;
    st->config.keep_in_tray = false;
    st->config.sort_mode = SORT_RECENT;
    st->config.list_view = false;
    st->config.low_bloat_applied = false;
    st->config.default_proton[0] = '\0';

    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/config.json", st->config_dir);
    yyjson_doc *doc = yyjson_read_file(path, 0, NULL, NULL);
    if (!doc) return;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (yyjson_is_obj(root)) {
        yyjson_val *v;
        if ((v = yyjson_obj_get(root, "auto_close_steam")) && yyjson_is_bool(v)) st->config.auto_close_steam = yyjson_get_bool(v);
        if ((v = yyjson_obj_get(root, "default_gamemode")) && yyjson_is_bool(v)) st->config.default_gamemode = yyjson_get_bool(v);
        if ((v = yyjson_obj_get(root, "default_mangohud")) && yyjson_is_bool(v)) st->config.default_mangohud = yyjson_get_bool(v);
        if ((v = yyjson_obj_get(root, "default_gamescope")) && yyjson_is_bool(v)) st->config.default_gamescope = yyjson_get_bool(v);
        if ((v = yyjson_obj_get(root, "keep_in_tray")) && yyjson_is_bool(v)) st->config.keep_in_tray = yyjson_get_bool(v);
        if ((v = yyjson_obj_get(root, "low_bloat_applied")) && yyjson_is_bool(v)) st->config.low_bloat_applied = yyjson_get_bool(v);
        if ((v = yyjson_obj_get(root, "list_view")) && yyjson_is_bool(v)) st->config.list_view = yyjson_get_bool(v);
        if ((v = yyjson_obj_get(root, "sort_mode")) && yyjson_is_int(v)) {
            int sm = yyjson_get_int(v);
            if (sm >= SORT_RECENT && sm <= SORT_SIZE) st->config.sort_mode = (SortMode)sm;
        }
        if ((v = yyjson_obj_get(root, "default_proton")) && yyjson_is_str(v))
            safe_copy(st->config.default_proton, sizeof(st->config.default_proton), yyjson_get_str(v));
    }
    yyjson_doc_free(doc);
}

static void apply_wlplay_overrides_and_collections(SteamState *st) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/config.json", st->config_dir);
    yyjson_doc *doc = yyjson_read_file(path, 0, NULL, NULL);
    if (!doc) return;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) { yyjson_doc_free(doc); return; }

    /* Local favorites toggle overrides */
    yyjson_val *favs = yyjson_obj_get(root, "local_favorites");
    if (yyjson_is_obj(favs)) {
        size_t idx, max;
        yyjson_val *k, *v;
        yyjson_obj_foreach(favs, idx, max, k, v) {
            uint32_t appid = (uint32_t)strtoul(yyjson_get_str(k), NULL, 10);
            Game *g = steam_find_game(st, appid);
            if (g && yyjson_is_bool(v)) g->is_favorite = yyjson_get_bool(v);
        }
    }

    /* Per-game launch overrides */
    yyjson_val *games = yyjson_obj_get(root, "games");
    if (yyjson_is_obj(games)) {
        size_t idx, max;
        yyjson_val *k, *v;
        yyjson_obj_foreach(games, idx, max, k, v) {
            if (!yyjson_is_obj(v)) continue;
            uint32_t appid = (uint32_t)strtoul(yyjson_get_str(k), NULL, 10);
            Game *g = steam_find_game(st, appid);
            if (!g) continue;
            g->has_override = true;
            yyjson_val *f;
            if ((f = yyjson_obj_get(v, "launch_mode")) && yyjson_is_int(f))
                g->launch_mode = yyjson_get_int(f) == 1 ? LAUNCH_DIRECT : LAUNCH_STEAM_SILENT;
            if ((f = yyjson_obj_get(v, "proton")) && yyjson_is_str(f))
                safe_copy(g->proton_name, sizeof(g->proton_name), yyjson_get_str(f));
            if ((f = yyjson_obj_get(v, "gamemode")) && yyjson_is_bool(f)) g->use_gamemode = yyjson_get_bool(f);
            if ((f = yyjson_obj_get(v, "mangohud")) && yyjson_is_bool(f)) g->use_mangohud = yyjson_get_bool(f);
            if ((f = yyjson_obj_get(v, "gamescope")) && yyjson_is_bool(f)) g->use_gamescope = yyjson_get_bool(f);
            if ((f = yyjson_obj_get(v, "auto_close_steam")) && yyjson_is_bool(f)) g->auto_close_steam = yyjson_get_bool(f);
            if ((f = yyjson_obj_get(v, "launch_args")) && yyjson_is_str(f))
                safe_copy(g->launch_args, sizeof(g->launch_args), yyjson_get_str(f));
        }
    }

    /* Local custom collections */
    yyjson_val *cols = yyjson_obj_get(root, "local_collections");
    if (yyjson_is_arr(cols)) {
        size_t idx, max;
        yyjson_val *cval;
        yyjson_arr_foreach(cols, idx, max, cval) {
            if (!yyjson_is_obj(cval)) continue;
            const char *cid = yyjson_get_str(yyjson_obj_get(cval, "id"));
            const char *cname = yyjson_get_str(yyjson_obj_get(cval, "name"));
            if (!cid || !cname) continue;
            Collection *col = ensure_collection(st, cid, cname, false);
            if (!col) continue;
            yyjson_val *arr = yyjson_obj_get(cval, "appids");
            if (yyjson_is_arr(arr)) {
                size_t aidx, amax;
                yyjson_val *av;
                yyjson_arr_foreach(arr, aidx, amax, av) {
                    if (yyjson_is_uint(av) || yyjson_is_int(av))
                        col_add_appid(col, (uint32_t)yyjson_get_uint(av));
                }
            }
        }
    }

    yyjson_doc_free(doc);
}

static void load_nonsteam_json(SteamState *st) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/nonsteam.json", st->config_dir);
    yyjson_doc *doc = yyjson_read_file(path, 0, NULL, NULL);
    if (!doc) return;
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *arr = yyjson_is_obj(root) ? yyjson_obj_get(root, "games") : root;
    if (yyjson_is_arr(arr)) {
        size_t idx, max;
        yyjson_val *item;
        yyjson_arr_foreach(arr, idx, max, item) {
            if (!yyjson_is_obj(item)) continue;
            const char *name = yyjson_get_str(yyjson_obj_get(item, "name"));
            const char *exe = yyjson_get_str(yyjson_obj_get(item, "exe"));
            if (!name || !*name || !exe || !*exe) continue;
            yyjson_val *idv = yyjson_obj_get(item, "appid");
            uint32_t appid = (idv && (yyjson_is_uint(idv) || yyjson_is_int(idv)))
                                 ? (uint32_t)yyjson_get_uint(idv)
                                 : (0x80000000u | (fnv1a_32(name) & 0x7fffffffu));
            Game *g = steam_ensure_game(st, appid);
            if (!g) continue;
            g->is_nonsteam = true;
            g->from_steam_shortcuts = false;
            g->is_installed = true;
            g->launch_mode = LAUNCH_DIRECT;
            safe_copy(g->name, sizeof(g->name), name);
            safe_copy(g->developer, sizeof(g->developer), "Non-Steam");
            safe_copy(g->nonsteam_exe, sizeof(g->nonsteam_exe), exe);
            const char *wd = yyjson_get_str(yyjson_obj_get(item, "workdir"));
            if (wd && *wd) safe_copy(g->nonsteam_workdir, sizeof(g->nonsteam_workdir), wd);
            const char *pfx = yyjson_get_str(yyjson_obj_get(item, "prefix"));
            if (pfx && *pfx) safe_copy(g->nonsteam_prefix, sizeof(g->nonsteam_prefix), pfx);
            else {
                char slug[64];
                make_slug(name, slug, sizeof(slug));
                snprintf(g->nonsteam_prefix, sizeof(g->nonsteam_prefix), "%s/%s", st->prefixes_dir, slug);
            }
            const char *pn = yyjson_get_str(yyjson_obj_get(item, "proton"));
            if (pn) safe_copy(g->proton_name, sizeof(g->proton_name), pn);
            const char *la = yyjson_get_str(yyjson_obj_get(item, "launch_args"));
            if (la) safe_copy(g->launch_args, sizeof(g->launch_args), la);
            const char *cov = yyjson_get_str(yyjson_obj_get(item, "cover"));
            if (cov) safe_copy(g->cover_path, sizeof(g->cover_path), cov);
            yyjson_val *f;
            if ((f = yyjson_obj_get(item, "gamemode")) && yyjson_is_bool(f)) g->use_gamemode = yyjson_get_bool(f);
            if ((f = yyjson_obj_get(item, "mangohud")) && yyjson_is_bool(f)) g->use_mangohud = yyjson_get_bool(f);
            if ((f = yyjson_obj_get(item, "gamescope")) && yyjson_is_bool(f)) g->use_gamescope = yyjson_get_bool(f);
            if ((f = yyjson_obj_get(item, "favorite")) && yyjson_is_bool(f)) g->is_favorite = yyjson_get_bool(f);
            if ((f = yyjson_obj_get(item, "playtime_min")) && yyjson_is_uint(f)) g->playtime_min = (uint32_t)yyjson_get_uint(f);
            if ((f = yyjson_obj_get(item, "last_played")) && yyjson_is_int(f)) g->last_played = yyjson_get_sint(f);
            g->is_linux_native = !ends_with_ci(exe, ".exe") && !ends_with_ci(exe, ".bat") && !ends_with_ci(exe, ".msi");
            if (g->nonsteam_workdir[0]) safe_copy(g->install_dir, sizeof(g->install_dir), g->nonsteam_workdir);
            else {
                char tmp[PATH_MAX];
                safe_copy(tmp, sizeof(tmp), exe);
                safe_copy(g->install_dir, sizeof(g->install_dir), dirname(tmp));
            }
        }
    }
    yyjson_doc_free(doc);
}

static bool save_nonsteam_json(const SteamState *st) {
    mkdir_p(st->config_dir);
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_val *arr = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "games", arr);

    for (size_t i = 0; i < st->game_count; i++) {
        const Game *g = &st->games[i];
        if (!g->is_nonsteam || g->from_steam_shortcuts) continue;
        yyjson_mut_val *o = yyjson_mut_obj(doc);
        yyjson_mut_obj_add_uint(doc, o, "appid", g->appid);
        yyjson_mut_obj_add_str(doc, o, "name", g->name);
        yyjson_mut_obj_add_str(doc, o, "exe", g->nonsteam_exe);
        yyjson_mut_obj_add_str(doc, o, "workdir", g->nonsteam_workdir);
        yyjson_mut_obj_add_str(doc, o, "prefix", g->nonsteam_prefix);
        yyjson_mut_obj_add_str(doc, o, "proton", g->proton_name);
        yyjson_mut_obj_add_str(doc, o, "launch_args", g->launch_args);
        yyjson_mut_obj_add_str(doc, o, "cover", g->cover_path);
        yyjson_mut_obj_add_bool(doc, o, "gamemode", g->use_gamemode);
        yyjson_mut_obj_add_bool(doc, o, "mangohud", g->use_mangohud);
        yyjson_mut_obj_add_bool(doc, o, "gamescope", g->use_gamescope);
        yyjson_mut_obj_add_bool(doc, o, "favorite", g->is_favorite);
        yyjson_mut_obj_add_uint(doc, o, "playtime_min", g->playtime_min);
        yyjson_mut_obj_add_sint(doc, o, "last_played", g->last_played);
        yyjson_mut_arr_append(arr, o);
    }

    char path[PATH_MAX], tmp[PATH_MAX + 16];
    snprintf(path, sizeof(path), "%s/nonsteam.json", st->config_dir);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    bool ok = yyjson_mut_write_file(tmp, doc, YYJSON_WRITE_PRETTY, NULL, NULL);
    yyjson_mut_doc_free(doc);
    if (!ok) { unlink(tmp); return false; }
    return rename(tmp, path) == 0;
}

bool steam_save_config(const SteamState *st) {
    mkdir_p(st->config_dir);
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);

    yyjson_mut_obj_add_bool(doc, root, "auto_close_steam", st->config.auto_close_steam);
    yyjson_mut_obj_add_bool(doc, root, "default_gamemode", st->config.default_gamemode);
    yyjson_mut_obj_add_bool(doc, root, "default_mangohud", st->config.default_mangohud);
    yyjson_mut_obj_add_bool(doc, root, "default_gamescope", st->config.default_gamescope);
    yyjson_mut_obj_add_bool(doc, root, "keep_in_tray", st->config.keep_in_tray);
    yyjson_mut_obj_add_str(doc, root, "default_proton", st->config.default_proton);
    yyjson_mut_obj_add_int(doc, root, "sort_mode", (int)st->config.sort_mode);
    yyjson_mut_obj_add_bool(doc, root, "list_view", st->config.list_view);
    yyjson_mut_obj_add_bool(doc, root, "low_bloat_applied", st->config.low_bloat_applied);

    yyjson_mut_val *favs = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_val(doc, root, "local_favorites", favs);

    yyjson_mut_val *games = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_val(doc, root, "games", games);

    for (size_t i = 0; i < st->game_count; i++) {
        const Game *g = &st->games[i];
        if (g->is_nonsteam) continue;
        char kbuf[32];
        snprintf(kbuf, sizeof(kbuf), "%u", g->appid);
        if (g->is_favorite) yyjson_mut_obj_add(favs, yyjson_mut_strcpy(doc, kbuf), yyjson_mut_bool(doc, true));
        if (g->has_override) {
            yyjson_mut_val *o = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_int(doc, o, "launch_mode", (int)g->launch_mode);
            yyjson_mut_obj_add_str(doc, o, "proton", g->proton_name);
            yyjson_mut_obj_add_bool(doc, o, "gamemode", g->use_gamemode);
            yyjson_mut_obj_add_bool(doc, o, "mangohud", g->use_mangohud);
            yyjson_mut_obj_add_bool(doc, o, "gamescope", g->use_gamescope);
            yyjson_mut_obj_add_bool(doc, o, "auto_close_steam", g->auto_close_steam);
            yyjson_mut_obj_add_str(doc, o, "launch_args", g->launch_args);
            yyjson_mut_obj_add(games, yyjson_mut_strcpy(doc, kbuf), o);
        }
    }

    yyjson_mut_val *lcols = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "local_collections", lcols);
    for (size_t i = 0; i < st->col_count; i++) {
        const Collection *c = &st->collections[i];
        if (c->is_steam_cloud) continue;
        yyjson_mut_val *co = yyjson_mut_obj(doc);
        yyjson_mut_obj_add_str(doc, co, "id", c->id);
        yyjson_mut_obj_add_str(doc, co, "name", c->name);
        yyjson_mut_val *ids = yyjson_mut_arr(doc);
        for (size_t j = 0; j < c->count; j++) yyjson_mut_arr_add_uint(doc, ids, c->appids[j]);
        yyjson_mut_obj_add_val(doc, co, "appids", ids);
        yyjson_mut_arr_append(lcols, co);
    }

    char path[PATH_MAX], tmp[PATH_MAX + 16];
    snprintf(path, sizeof(path), "%s/config.json", st->config_dir);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    bool ok = yyjson_mut_write_file(tmp, doc, YYJSON_WRITE_PRETTY, NULL, NULL);
    yyjson_mut_doc_free(doc);
    if (!ok) { unlink(tmp); return false; }
    return rename(tmp, path) == 0;
}

/* ---------- Full Local Library Load ---------- */

typedef struct {
    SteamState *st;
    uint32_t *tool_ids;
    size_t tool_count;
    size_t tool_cap;
} AppInfoCtx;

static void record_tool_id(AppInfoCtx *ctx, uint32_t id) {
    if (ctx->tool_count == ctx->tool_cap) {
        size_t ncap = ctx->tool_cap ? ctx->tool_cap * 2 : 64;
        uint32_t *na = realloc(ctx->tool_ids, ncap * sizeof(uint32_t));
        if (!na) return;
        ctx->tool_ids = na;
        ctx->tool_cap = ncap;
    }
    ctx->tool_ids[ctx->tool_count++] = id;
}

static bool is_tool_id(const AppInfoCtx *ctx, uint32_t id) {
    for (size_t i = 0; i < ctx->tool_count; i++) {
        if (ctx->tool_ids[i] == id) return true;
    }
    return false;
}

static void on_appinfo_meta(const AppInfoMeta *m, void *ud) {
    AppInfoCtx *ctx = ud;
    if (!m || m->appid == 0) return;

    bool is_game = (strcasecmp(m->type, "Game") == 0);
    if (!is_game) {
        record_tool_id(ctx, m->appid);
        return;
    }
    if (!m->name[0]) return;

    Game *g = steam_ensure_game(ctx->st, m->appid);
    if (!g) return;
    if (!g->name[0]) safe_copy(g->name, sizeof(g->name), m->name);
    if (!g->developer[0]) safe_copy(g->developer, sizeof(g->developer), m->developer[0] ? m->developer : m->publisher);
    safe_copy(g->oslist, sizeof(g->oslist), m->oslist);
    g->is_linux_native = (strcasestr(m->oslist, "linux") != NULL);
    safe_copy(g->exe_linux, sizeof(g->exe_linux), m->exe_linux);
    safe_copy(g->args_linux, sizeof(g->args_linux), m->args_linux);
    safe_copy(g->wd_linux, sizeof(g->wd_linux), m->wd_linux);
    safe_copy(g->exe_win, sizeof(g->exe_win), m->exe_win);
    safe_copy(g->args_win, sizeof(g->args_win), m->args_win);
    safe_copy(g->wd_win, sizeof(g->wd_win), m->wd_win);
    normalize_slashes(g->exe_win);
    normalize_slashes(g->wd_win);
}

static void load_login_user(SteamState *st) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/config/loginusers.vdf", st->steam_root);
    VdfNode *root = vdf_parse_file(path);
    if (!root) return;
    VdfNode *users = vdf_find(root, "users");
    if (users) {
        VdfNode *best = NULL;
        for (size_t i = 0; i < users->n_children; i++) {
            VdfNode *u = users->children[i];
            if (!u->is_section) continue;
            if (!best || strcmp(vdf_str(u, "MostRecent", "0"), "1") == 0) best = u;
        }
        if (best) {
            safe_copy(st->steamid64, sizeof(st->steamid64), best->key);
            uint64_t sid64 = strtoull(best->key, NULL, 10);
            if (sid64 > 76561197960265728ULL)
                st->account_id = (uint32_t)(sid64 - 76561197960265728ULL);
            safe_copy(st->account_name, sizeof(st->account_name), vdf_str(best, "AccountName", ""));
            safe_copy(st->persona_name, sizeof(st->persona_name), vdf_str(best, "PersonaName", st->account_name));
            snprintf(st->avatar_path, sizeof(st->avatar_path), "%s/config/avatarcache/%s.png",
                     st->steam_root, st->steamid64);
            if (!file_exists(st->avatar_path)) st->avatar_path[0] = '\0';
        }
    }
    vdf_free(root);
}

static void load_library_folders_and_manifests(SteamState *st) {
    add_lib_path(st, st->steam_root);
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/steamapps/libraryfolders.vdf", st->steam_root);
    VdfNode *root = vdf_parse_file(path);
    if (root) {
        VdfNode *lf = vdf_find(root, "libraryfolders");
        if (lf) {
            for (size_t i = 0; i < lf->n_children; i++) {
                VdfNode *sec = lf->children[i];
                if (!sec->is_section) continue;
                const char *p = vdf_str(sec, "path", NULL);
                if (p && *p) add_lib_path(st, p);
            }
        }
        vdf_free(root);
    }

    /* Scan installed appmanifests across all libraries */
    for (size_t li = 0; li < st->lib_count; li++) {
        char sa_dir[PATH_MAX];
        snprintf(sa_dir, sizeof(sa_dir), "%s/steamapps", st->lib_paths[li]);
        DIR *d = opendir(sa_dir);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strncmp(de->d_name, "appmanifest_", 12) != 0 || !ends_with_ci(de->d_name, ".acf"))
                continue;
            char mpath[PATH_MAX];
            if (!path_join2(mpath, sizeof(mpath), sa_dir, de->d_name)) continue;
            VdfNode *mr = vdf_parse_file(mpath);
            if (!mr) continue;
            VdfNode *as = vdf_find(mr, "AppState");
            if (as) {
                uint32_t appid = (uint32_t)vdf_u64(as, "appid", 0);
                if (appid > 0) {
                    Game *g = steam_ensure_game(st, appid);
                    if (g) {
                        const char *nm = vdf_str(as, "name", "");
                        if (nm[0]) safe_copy(g->name, sizeof(g->name), nm);
                        g->state_flags = (uint32_t)vdf_u64(as, "StateFlags", 0);
                        g->size_on_disk = vdf_u64(as, "SizeOnDisk", 0);
                        g->bytes_to_download = vdf_u64(as, "BytesToDownload", 0);
                        g->bytes_downloaded = vdf_u64(as, "BytesDownloaded", 0);
                        g->bytes_to_stage = vdf_u64(as, "BytesToStage", 0);
                        g->bytes_staged = vdf_u64(as, "BytesStaged", 0);
                        int64_t lp = vdf_i64(as, "LastPlayed", 0);
                        if (lp > g->last_played) g->last_played = lp;
                        const char *idir = vdf_str(as, "installdir", "");
                        if (idir[0]) {
                            snprintf(g->install_dir, sizeof(g->install_dir), "%s/steamapps/common/%s",
                                     st->lib_paths[li], idir);
                        }
                        g->is_installed = true;
                        g->update_required = ((g->state_flags & 2u) != 0);
                        g->is_downloading = ((g->state_flags & (256u | 512u | 1024u | 2048u)) != 0);
                    }
                }
            }
            vdf_free(mr);
        }
        closedir(d);

        /* Scan Protons & SteamLinuxRuntime in this library */
        char common_dir[PATH_MAX];
        snprintf(common_dir, sizeof(common_dir), "%s/steamapps/common", st->lib_paths[li]);
        scan_protons_in_dir(st, common_dir, false);
    }

    /* Scan custom compatibilitytools.d */
    char compat_dir[PATH_MAX];
    snprintf(compat_dir, sizeof(compat_dir), "%s/compatibilitytools.d", st->steam_root);
    scan_protons_in_dir(st, compat_dir, true);

    if (st->proton_count > 1) qsort(st->protons, st->proton_count, sizeof(ProtonTool), cmp_protons);
}

static void load_appinfo_shards(SteamState *st, AppInfoCtx *ctx) {
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s/appcache/appinfo", st->steam_root);
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    char fpath[PATH_MAX];
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "appinfo_", 8) != 0 || !ends_with_ci(de->d_name, ".vdf"))
            continue;
        if (path_join2(fpath, sizeof(fpath), dir, de->d_name))
            vdf_parse_appinfo_shard(fpath, on_appinfo_meta, ctx);
    }
    closedir(d);
}

static void load_localconfig(SteamState *st) {
    if (st->account_id == 0) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/userdata/%u/config/localconfig.vdf", st->steam_root, st->account_id);
    VdfNode *root = vdf_parse_file(path);
    if (!root) return;

    VdfNode *store = vdf_find(root, "UserLocalConfigStore");
    if (store) {
        VdfNode *sys = vdf_find(store, "system");
        VdfNode *wv = vdf_find(store, "WebViews");
        VdfNode *sm = vdf_find_path(store, "Software.Valve.Steam");
        bool no_ovl = (sys && strcmp(vdf_str(sys, "EnableGameOverlay", "1"), "0") == 0);
        bool low_p = (strcmp(vdf_str(store, "LibraryLowPerfMode", "0"), "1") == 0);
        bool no_gpu = (wv && strcmp(vdf_str(wv, "GPUWebViews", "1"), "0") == 0);
        bool small_m = (sm && strcmp(vdf_str(sm, "SmallMode", "0"), "1") == 0);
        bool no_shader = false;
        char cpath[PATH_MAX];
        snprintf(cpath, sizeof(cpath), "%s/config/config.vdf", st->steam_root);
        VdfNode *croot = vdf_parse_file(cpath);
        if (croot) {
            VdfNode *scm = vdf_find_path(croot, "InstallConfigStore.Software.Valve.Steam.ShaderCacheManager");
            no_shader = (scm && strcmp(vdf_str(scm, "DisableShaderCache", "0"), "1") == 0);
            vdf_free(croot);
        }
        st->steam_low_bloat_verified = (no_ovl && low_p && no_gpu && small_m && no_shader);

        VdfNode *apps = vdf_find_path(store, "Software.Valve.Steam.apps");
        if (apps) {
            for (size_t i = 0; i < apps->n_children; i++) {
                VdfNode *a = apps->children[i];
                if (!a->is_section) continue;
                uint32_t appid = (uint32_t)strtoul(a->key, NULL, 10);
                Game *g = steam_find_game(st, appid);
                if (!g) continue;
                int64_t lp = vdf_i64(a, "LastPlayed", 0);
                if (lp > g->last_played) g->last_played = lp;
                uint32_t pt = (uint32_t)vdf_u64(a, "Playtime", 0);
                if (pt > g->playtime_min) g->playtime_min = pt;
                const char *lo = vdf_str(a, "LaunchOptions", "");
                if (lo[0] && !g->launch_args[0]) safe_copy(g->launch_args, sizeof(g->launch_args), lo);
            }
        }
    }
    vdf_free(root);
}

static void load_cloud_collections(SteamState *st) {
    if (st->account_id == 0) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/userdata/%u/config/cloudstorage/cloud-storage-namespace-1.json",
             st->steam_root, st->account_id);
    yyjson_doc *doc = yyjson_read_file(path, 0, NULL, NULL);
    if (!doc) return;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_arr(root)) { yyjson_doc_free(doc); return; }

    size_t idx, max;
    yyjson_val *pair;
    yyjson_arr_foreach(root, idx, max, pair) {
        if (!yyjson_is_arr(pair) || yyjson_arr_size(pair) < 2) continue;
        const char *key = yyjson_get_str(yyjson_arr_get(pair, 0));
        yyjson_val *obj = yyjson_arr_get(pair, 1);
        if (!key || strncmp(key, "user-collections.", 17) != 0 || !yyjson_is_obj(obj)) continue;
        yyjson_val *del = yyjson_obj_get(obj, "is_deleted");
        if (del && yyjson_is_bool(del) && yyjson_get_bool(del)) continue;
        const char *vstr = yyjson_get_str(yyjson_obj_get(obj, "value"));
        if (!vstr || !*vstr) continue;

        yyjson_doc *vdoc = yyjson_read(vstr, strlen(vstr), 0);
        if (!vdoc) continue;
        yyjson_val *vr = yyjson_doc_get_root(vdoc);
        if (yyjson_is_obj(vr)) {
            const char *cid = yyjson_get_str(yyjson_obj_get(vr, "id"));
            const char *cname = yyjson_get_str(yyjson_obj_get(vr, "name"));
            yyjson_val *added = yyjson_obj_get(vr, "added");
            if (cid && yyjson_is_arr(added)) {
                bool is_fav = (strcmp(cid, "favorite") == 0);
                bool is_hid = (strcmp(cid, "hidden") == 0);
                Collection *col = (!is_fav && !is_hid && cname && *cname)
                                      ? ensure_collection(st, cid, cname, true)
                                      : NULL;
                size_t aidx, amax;
                yyjson_val *av;
                yyjson_arr_foreach(added, aidx, amax, av) {
                    if (!yyjson_is_uint(av) && !yyjson_is_int(av)) continue;
                    uint32_t appid = (uint32_t)yyjson_get_uint(av);
                    Game *g = steam_find_game(st, appid);
                    if (is_fav && g) g->is_favorite = true;
                    if (is_hid && g) g->is_hidden = true;
                    if (col && g) col_add_appid(col, appid);
                }
            }
        }
        yyjson_doc_free(vdoc);
    }
    yyjson_doc_free(doc);
}

static void load_achievement_progress(SteamState *st) {
    if (st->account_id == 0) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/userdata/%u/config/librarycache/achievement_progress.json",
             st->steam_root, st->account_id);
    yyjson_doc *doc = yyjson_read_file(path, 0, NULL, NULL);
    if (!doc) return;
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *mc = yyjson_is_obj(root) ? yyjson_obj_get(root, "mapCache") : NULL;
    if (yyjson_is_arr(mc)) {
        size_t idx, max;
        yyjson_val *pair;
        yyjson_arr_foreach(mc, idx, max, pair) {
            if (!yyjson_is_arr(pair) || yyjson_arr_size(pair) < 2) continue;
            uint32_t appid = (uint32_t)yyjson_get_uint(yyjson_arr_get(pair, 0));
            yyjson_val *o = yyjson_arr_get(pair, 1);
            Game *g = steam_find_game(st, appid);
            if (!g || !yyjson_is_obj(o)) continue;
            yyjson_val *u = yyjson_obj_get(o, "unlocked");
            yyjson_val *t = yyjson_obj_get(o, "total");
            if (u && yyjson_is_int(u)) g->ach_unlocked = yyjson_get_int(u);
            if (t && yyjson_is_int(t)) g->ach_total = yyjson_get_int(t);
        }
    }
    yyjson_doc_free(doc);
}

static void load_steam_shortcuts(SteamState *st) {
    if (st->account_id == 0) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/userdata/%u/config/shortcuts.vdf", st->steam_root, st->account_id);
    SteamShortcut *arr = NULL;
    size_t count = 0;
    if (vdf_parse_shortcuts(path, &arr, &count) <= 0) return;
    for (size_t i = 0; i < count; i++) {
        uint32_t id = arr[i].appid ? arr[i].appid : (0x90000000u | (fnv1a_32(arr[i].name) & 0x0fffffffu));
        Game *g = steam_ensure_game(st, id);
        if (!g) continue;
        g->is_nonsteam = true;
        g->from_steam_shortcuts = true;
        g->is_installed = true;
        g->launch_mode = LAUNCH_DIRECT;
        safe_copy(g->name, sizeof(g->name), arr[i].name[0] ? arr[i].name : "Shortcut");
        safe_copy(g->developer, sizeof(g->developer), "Steam Shortcut");
        safe_copy(g->nonsteam_exe, sizeof(g->nonsteam_exe), arr[i].exe);
        safe_copy(g->nonsteam_workdir, sizeof(g->nonsteam_workdir), arr[i].start_dir);
        safe_copy(g->launch_args, sizeof(g->launch_args), arr[i].launch_opts);
        safe_copy(g->install_dir, sizeof(g->install_dir), arr[i].start_dir);
        if (arr[i].icon[0] && file_exists(arr[i].icon))
            safe_copy(g->cover_path, sizeof(g->cover_path), arr[i].icon);
        snprintf(g->nonsteam_prefix, sizeof(g->nonsteam_prefix), "%s/steamapps/compatdata/%u",
                 st->steam_root, id);
        g->is_linux_native = !ends_with_ci(arr[i].exe, ".exe") && !ends_with_ci(arr[i].exe, ".bat");
    }
    free(arr);
}

static void prune_non_games(SteamState *st, const AppInfoCtx *ctx) {
    size_t w = 0;
    for (size_t i = 0; i < st->game_count; i++) {
        Game *g = &st->games[i];
        if (!g->is_nonsteam && (is_tool_id(ctx, g->appid) || g->appid == 228980u || !g->name[0])) {
            continue;
        }
        if (w != i) st->games[w] = st->games[i];
        w++;
    }
    st->game_count = w;
}

static int cmp_collections(const void *a, const void *b) {
    const Collection *ca = a, *cb = b;
    return strcasecmp(ca->name, cb->name);
}

static void clear_loaded_data(SteamState *st) {
    free(st->games);
    st->games = NULL;
    st->game_count = 0;
    st->game_cap = 0;

    for (size_t i = 0; i < st->col_count; i++) free(st->collections[i].appids);
    free(st->collections);
    st->collections = NULL;
    st->col_count = 0;

    for (size_t i = 0; i < st->lib_count; i++) free(st->lib_paths[i]);
    free(st->lib_paths);
    st->lib_paths = NULL;
    st->lib_count = 0;

    free(st->protons);
    st->protons = NULL;
    st->proton_count = 0;
    st->runtime_v4_entry[0] = '\0';
}

bool steam_reload(SteamState *st) {
    if (!st) return false;
    pid_t keep_pid = st->running_direct_pid;
    uint32_t keep_appid = st->running_direct_appid;
    clear_loaded_data(st);

    load_wlplay_config(st);
    load_login_user(st);
    load_library_folders_and_manifests(st);

    AppInfoCtx ctx = { .st = st };
    load_appinfo_shards(st, &ctx);
    prune_non_games(st, &ctx);
    free(ctx.tool_ids);

    load_localconfig(st);
    load_cloud_collections(st);
    load_achievement_progress(st);
    load_steam_shortcuts(st);
    load_nonsteam_json(st);
    apply_wlplay_overrides_and_collections(st);

    for (size_t i = 0; i < st->game_count; i++) {
        if (!st->games[i].cover_path[0]) scan_game_art(st, &st->games[i]);
    }

    /* Drop empty Steam Cloud collections so sidebar stays crisp */
    size_t cw = 0;
    for (size_t i = 0; i < st->col_count; i++) {
        if (st->collections[i].is_steam_cloud && st->collections[i].count == 0) {
            free(st->collections[i].appids);
            continue;
        }
        if (cw != i) st->collections[cw] = st->collections[i];
        cw++;
    }
    st->col_count = cw;
    if (st->col_count > 1) qsort(st->collections, st->col_count, sizeof(Collection), cmp_collections);

    st->running_direct_pid = keep_pid;
    st->running_direct_appid = keep_appid;
    steam_poll_live(st);
    return true;
}

bool steam_init(SteamState *st) {
    if (!st) return false;
    memset(st, 0, sizeof(*st));

    const char *home = getenv("HOME");
    if (!home) home = "/tmp";
    const char *xdg_cfg = getenv("XDG_CONFIG_HOME");
    const char *xdg_data = getenv("XDG_DATA_HOME");

    if (xdg_data && *xdg_data) snprintf(st->steam_root, sizeof(st->steam_root), "%s/Steam", xdg_data);
    else snprintf(st->steam_root, sizeof(st->steam_root), "%s/.local/share/Steam", home);

    if (xdg_cfg && *xdg_cfg) snprintf(st->config_dir, sizeof(st->config_dir), "%s/wlplay", xdg_cfg);
    else snprintf(st->config_dir, sizeof(st->config_dir), "%s/.config/wlplay", home);

    if (xdg_data && *xdg_data) snprintf(st->prefixes_dir, sizeof(st->prefixes_dir), "%s/wlplay/prefixes", xdg_data);
    else snprintf(st->prefixes_dir, sizeof(st->prefixes_dir), "%s/.local/share/wlplay/prefixes", home);

    st->has_gamemode = is_exec_file("/usr/bin/gamemoderun");
    st->has_mangohud = is_exec_file("/usr/bin/mangohud");
    st->has_gamescope = is_exec_file("/usr/bin/gamescope");

    return steam_reload(st);
}

void steam_free(SteamState *st) {
    if (!st) return;
    clear_loaded_data(st);
}

/* ---------- Live State Polling (Zero Overhead) ---------- */

bool steam_is_process_running(const SteamState *st) {
    if (!st) return false;
    char pidpath[PATH_MAX];
    snprintf(pidpath, sizeof(pidpath), "%s/steam.pid", st->steam_root);
    FILE *f = fopen(pidpath, "r");
    if (f) {
        long pid = 0;
        if (fscanf(f, "%ld", &pid) == 1 && pid > 1) {
            fclose(f);
            char comm_path[64], comm[64] = {0};
            snprintf(comm_path, sizeof(comm_path), "/proc/%ld/comm", pid);
            FILE *cf = fopen(comm_path, "r");
            if (cf) {
                if (fgets(comm, sizeof(comm), cf)) {
                    fclose(cf);
                    if (strncmp(comm, "steam", 5) == 0) return true;
                } else {
                    fclose(cf);
                }
            }
        } else {
            fclose(f);
        }
    }
    /* Fallback: check ~/.steam/steam.pid */
    const char *home = getenv("HOME");
    if (home) {
        snprintf(pidpath, sizeof(pidpath), "%s/.steam/steam.pid", home);
        f = fopen(pidpath, "r");
        if (f) {
            long pid = 0;
            if (fscanf(f, "%ld", &pid) == 1 && pid > 1) {
                fclose(f);
                if (kill((pid_t)pid, 0) == 0) return true;
            } else {
                fclose(f);
            }
        }
    }
    return false;
}

uint32_t steam_read_running_appid_from_log(const SteamState *st) {
    if (!st || !steam_is_process_running(st)) return 0;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/logs/gameprocess_log.txt", st->steam_root);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz <= 0) { fclose(f); return 0; }
    long start = sz > 32768 ? sz - 32768 : 0;
    fseek(f, start, SEEK_SET);
    size_t rlen = (size_t)(sz - start);
    char *buf = malloc(rlen + 1);
    if (!buf) { fclose(f); return 0; }
    size_t rn = fread(buf, 1, rlen, f);
    fclose(f);
    buf[rn] = '\0';

    uint32_t active[16] = {0};
    int n_act = 0;
    char *line = buf;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        char *p;
        if (strstr(line, "Client version:") != NULL) {
            n_act = 0;
        } else if ((p = strstr(line, "AppID ")) != NULL && strstr(line, "adding PID")) {
            uint32_t id = (uint32_t)strtoul(p + 6, NULL, 10);
            if (id > 0) {
                bool found = false;
                for (int i = 0; i < n_act; i++) if (active[i] == id) found = true;
                if (!found && n_act < 16) active[n_act++] = id;
            }
        } else if ((p = strstr(line, "Remove ")) != NULL && strstr(line, "from running list")) {
            uint32_t id = (uint32_t)strtoul(p + 7, NULL, 10);
            for (int i = 0; i < n_act; i++) {
                if (active[i] == id) {
                    active[i] = active[--n_act];
                    break;
                }
            }
        }
        line = nl ? nl + 1 : NULL;
    }
    free(buf);
    return n_act > 0 ? active[n_act - 1] : 0;
}

size_t steam_read_tracked_pids_from_log(const SteamState *st, uint32_t appid, pid_t *out, size_t max_out) {
    if (!st || appid == 0 || !out || max_out == 0) return 0;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/logs/gameprocess_log.txt", st->steam_root);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz <= 0) { fclose(f); return 0; }
    long start = sz > 65536 ? sz - 65536 : 0;
    fseek(f, start, SEEK_SET);
    size_t rlen = (size_t)(sz - start);
    char *buf = malloc(rlen + 1);
    if (!buf) { fclose(f); return 0; }
    size_t rn = fread(buf, 1, rlen, f);
    fclose(f);
    buf[rn] = '\0';

    pid_t pids[128];
    size_t cnt = 0;
    char add_pat[64], rm_pat[64], clr_pat[64];
    snprintf(add_pat, sizeof(add_pat), "AppID %u adding PID ", appid);
    snprintf(rm_pat, sizeof(rm_pat), "AppID %u no longer tracking PID ", appid);
    snprintf(clr_pat, sizeof(clr_pat), "Remove %u from running list", appid);
    size_t add_len = strlen(add_pat);
    size_t rm_len = strlen(rm_pat);

    char *line = buf;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        char *p;
        if (strstr(line, "Client version:") != NULL || strstr(line, clr_pat) != NULL) {
            cnt = 0;
        } else if ((p = strstr(line, add_pat)) != NULL) {
            long pid = strtol(p + add_len, NULL, 10);
            if (pid > 1) {
                bool dup = false;
                for (size_t i = 0; i < cnt; i++) if (pids[i] == (pid_t)pid) { dup = true; break; }
                if (!dup && cnt < 128) pids[cnt++] = (pid_t)pid;
            }
        } else if ((p = strstr(line, rm_pat)) != NULL) {
            long pid = strtol(p + rm_len, NULL, 10);
            for (size_t i = 0; i < cnt; i++) {
                if (pids[i] == (pid_t)pid) {
                    pids[i] = pids[--cnt];
                    break;
                }
            }
        }
        line = nl ? nl + 1 : NULL;
    }
    free(buf);

    size_t n_live = 0;
    for (size_t i = 0; i < cnt && n_live < max_out; i++) {
        if (kill(pids[i], 0) == 0) out[n_live++] = pids[i];
    }
    return n_live;
}

bool steam_has_active_downloads(const SteamState *st) {
    if (!st) return false;
    for (size_t li = 0; li < st->lib_count; li++) {
        char sa_dir[PATH_MAX];
        snprintf(sa_dir, sizeof(sa_dir), "%s/steamapps", st->lib_paths[li]);
        DIR *d = opendir(sa_dir);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strncmp(de->d_name, "appmanifest_", 12) != 0 || !ends_with_ci(de->d_name, ".acf"))
                continue;
            char mpath[PATH_MAX];
            if (!path_join2(mpath, sizeof(mpath), sa_dir, de->d_name)) continue;
            VdfNode *mr = vdf_parse_file(mpath);
            if (!mr) continue;
            VdfNode *as = vdf_find(mr, "AppState");
            uint32_t fl = as ? (uint32_t)vdf_u64(as, "StateFlags", 4) : 4;
            vdf_free(mr);
            if ((fl & (256u | 512u | 1024u | 2048u)) != 0) {
                closedir(d);
                return true;
            }
        }
        closedir(d);
    }
    return false;
}

bool steam_poll_live(SteamState *st) {
    if (!st) return false;
    bool changed = false;

    bool sr = steam_is_process_running(st);
    if (sr != st->steam_running) { st->steam_running = sr; changed = true; }

    /* Check direct-launched game PID */
    if (st->running_direct_pid > 0) {
        int wst = 0;
        pid_t r = waitpid(st->running_direct_pid, &wst, WNOHANG);
        if (r == st->running_direct_pid || (r < 0 && errno == ECHILD)) {
            st->running_direct_pid = 0;
            st->running_direct_appid = 0;
            changed = true;
        }
    }

    uint32_t steam_run = sr ? steam_read_running_appid_from_log(st) : 0;
    uint32_t combined_run = st->running_direct_appid ? st->running_direct_appid : steam_run;
    if (combined_run != st->running_appid) {
        st->running_appid = combined_run;
        changed = true;
    }

    /* Update per-game running & download manifests */
    double now = mono_sec();
    int dl_cnt = 0;
    double tot_bps = 0.0;

    for (size_t i = 0; i < st->game_count; i++) {
        Game *g = &st->games[i];
        bool run = (g->appid == combined_run && combined_run != 0);
        if (g->is_running != run) { g->is_running = run; changed = true; }
    }

    /* Refresh manifests when Steam is running or downloads were previously active */
    if (sr || st->active_downloads > 0) {
        for (size_t li = 0; li < st->lib_count; li++) {
            char sa_dir[PATH_MAX];
            snprintf(sa_dir, sizeof(sa_dir), "%s/steamapps", st->lib_paths[li]);
            DIR *d = opendir(sa_dir);
            if (!d) continue;
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (strncmp(de->d_name, "appmanifest_", 12) != 0 || !ends_with_ci(de->d_name, ".acf"))
                    continue;
                uint32_t appid = (uint32_t)strtoul(de->d_name + 12, NULL, 10);
                Game *g = steam_find_game(st, appid);
                if (!g) continue;
                char mpath[PATH_MAX];
                if (!path_join2(mpath, sizeof(mpath), sa_dir, de->d_name)) continue;
                VdfNode *mr = vdf_parse_file(mpath);
                if (!mr) continue;
                VdfNode *as = vdf_find(mr, "AppState");
                if (as) {
                    uint32_t fl = (uint32_t)vdf_u64(as, "StateFlags", 4);
                    uint64_t btot = vdf_u64(as, "BytesToDownload", 0);
                    uint64_t bcur = vdf_u64(as, "BytesDownloaded", 0);
                    uint64_t stot = vdf_u64(as, "BytesToStage", 0);
                    uint64_t scur = vdf_u64(as, "BytesStaged", 0);
                    uint64_t sod = vdf_u64(as, "SizeOnDisk", g->size_on_disk);
                    bool dl = ((fl & (256u | 512u | 1024u | 2048u)) != 0);
                    bool upd = ((fl & 2u) != 0);

                    if (fl != g->state_flags || bcur != g->bytes_downloaded || btot != g->bytes_to_download ||
                        scur != g->bytes_staged || sod != g->size_on_disk) {
                        changed = true;
                    }
                    if (dl && g->prev_dl_time > 0.0 && now > g->prev_dl_time + 0.25 && bcur >= g->prev_dl_bytes) {
                        double dt = now - g->prev_dl_time;
                        double inst = (double)(bcur - g->prev_dl_bytes) / dt;
                        g->dl_speed_bps = g->dl_speed_bps > 0.0 ? (g->dl_speed_bps * 0.6 + inst * 0.4) : inst;
                        g->prev_dl_bytes = bcur;
                        g->prev_dl_time = now;
                    } else if (dl && g->prev_dl_time <= 0.0) {
                        g->prev_dl_bytes = bcur;
                        g->prev_dl_time = now;
                    } else if (!dl) {
                        g->dl_speed_bps = 0.0;
                        g->prev_dl_time = 0.0;
                    }

                    if (dl && g->dl_speed_bps > 1024.0 && btot > bcur)
                        g->dl_eta_sec = (int)((double)(btot - bcur) / g->dl_speed_bps);
                    else
                        g->dl_eta_sec = 0;

                    g->state_flags = fl;
                    g->bytes_to_download = btot;
                    g->bytes_downloaded = bcur;
                    g->bytes_to_stage = stot;
                    g->bytes_staged = scur;
                    g->size_on_disk = sod;
                    g->is_installed = true;
                    g->is_downloading = dl;
                    g->update_required = upd;
                    if (dl) {
                        dl_cnt++;
                        tot_bps += g->dl_speed_bps;
                    }
                }
                vdf_free(mr);
            }
            closedir(d);
        }
    }

    if (dl_cnt != st->active_downloads) { st->active_downloads = dl_cnt; changed = true; }
    st->total_dl_bps = tot_bps;
    return changed;
}

/* ---------- On-Demand Game Detail (Disk Usage + Achievements) ---------- */

static uint64_t g_du_accum = 0;
static int du_cb(const char *fpath, const struct stat *sb, int typeflag, struct FTW *ftwbuf) {
    (void)fpath; (void)ftwbuf;
    if (typeflag == FTW_F && sb) g_du_accum += (uint64_t)sb->st_size;
    return 0;
}

static uint64_t dir_size_bytes(const char *path) {
    if (!dir_exists(path)) return 0;
    g_du_accum = 0;
    nftw(path, du_cb, 16, FTW_PHYS);
    return g_du_accum;
}

static void append_ach_array(yyjson_val *arr, Achievement **list, size_t *cnt, size_t *cap, bool def_achieved) {
    if (!yyjson_is_arr(arr)) return;
    size_t idx, max;
    yyjson_val *item;
    yyjson_arr_foreach(arr, idx, max, item) {
        if (!yyjson_is_obj(item)) continue;
        const char *name = yyjson_get_str(yyjson_obj_get(item, "strName"));
        if (!name || !*name) continue;
        const char *aid = yyjson_get_str(yyjson_obj_get(item, "strID"));
        bool dup = false;
        for (size_t k = 0; k < *cnt; k++) {
            if ((aid && *aid && strcmp((*list)[k].id, aid) == 0) || strcmp((*list)[k].name, name) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) continue;
        if (*cnt == *cap) {
            size_t ncap = *cap ? *cap * 2 : 32;
            Achievement *na = realloc(*list, ncap * sizeof(Achievement));
            if (!na) return;
            *list = na;
            *cap = ncap;
        }
        Achievement *a = &(*list)[(*cnt)++];
        memset(a, 0, sizeof(*a));
        safe_copy(a->id, sizeof(a->id), yyjson_get_str(yyjson_obj_get(item, "strID")));
        safe_copy(a->name, sizeof(a->name), name);
        safe_copy(a->desc, sizeof(a->desc), yyjson_get_str(yyjson_obj_get(item, "strDescription")));
        yyjson_val *ba = yyjson_obj_get(item, "bAchieved");
        a->achieved = (ba && yyjson_is_bool(ba)) ? yyjson_get_bool(ba) : def_achieved;
        yyjson_val *rt = yyjson_obj_get(item, "rtUnlocked");
        if (rt && (yyjson_is_int(rt) || yyjson_is_uint(rt))) a->unlocked_at = yyjson_get_sint(rt);
        yyjson_val *fp = yyjson_obj_get(item, "flAchieved");
        if (fp && yyjson_is_num(fp)) a->global_pct = (float)yyjson_get_num(fp);
    }
}

void steam_load_detail(const SteamState *st, const Game *g, GameDetail *out) {
    memset(out, 0, sizeof(*out));
    if (!st || !g) return;
    out->appid = g->appid;
    out->ach_unlocked = g->ach_unlocked;
    out->ach_total = g->ach_total;

    if (g->is_nonsteam) {
        safe_copy(out->compatdata_path, sizeof(out->compatdata_path), g->nonsteam_prefix);
        out->compatdata_bytes = dir_size_bytes(out->compatdata_path);
        safe_copy(out->cloud_sync_str, sizeof(out->cloud_sync_str), "Local only");
        return;
    }

    snprintf(out->compatdata_path, sizeof(out->compatdata_path), "%s/steamapps/compatdata/%u",
             st->steam_root, g->appid);
    snprintf(out->shadercache_path, sizeof(out->shadercache_path), "%s/steamapps/shadercache/%u",
             st->steam_root, g->appid);
    out->compatdata_bytes = dir_size_bytes(out->compatdata_path);
    out->shadercache_bytes = dir_size_bytes(out->shadercache_path);
    safe_copy(out->cloud_sync_str, sizeof(out->cloud_sync_str),
              g->launch_mode == LAUNCH_DIRECT ? "Bypassed in Direct mode" : "Synced via Steam");

    if (st->account_id == 0) return;
    char jpath[PATH_MAX];
    snprintf(jpath, sizeof(jpath), "%s/userdata/%u/config/librarycache/%u.json",
             st->steam_root, st->account_id, g->appid);
    yyjson_doc *doc = yyjson_read_file(jpath, 0, NULL, NULL);
    if (!doc) return;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (yyjson_is_arr(root)) {
        size_t idx, max;
        yyjson_val *pair;
        yyjson_arr_foreach(root, idx, max, pair) {
            if (!yyjson_is_arr(pair) || yyjson_arr_size(pair) < 2) continue;
            const char *k = yyjson_get_str(yyjson_arr_get(pair, 0));
            yyjson_val *obj = yyjson_arr_get(pair, 1);
            if (!k || strcmp(k, "achievements") != 0 || !yyjson_is_obj(obj)) continue;
            yyjson_val *d = yyjson_obj_get(obj, "data");
            if (!yyjson_is_obj(d)) continue;
            yyjson_val *nt = yyjson_obj_get(d, "nTotal");
            yyjson_val *na = yyjson_obj_get(d, "nAchieved");
            if (nt && yyjson_is_int(nt)) out->ach_total = yyjson_get_int(nt);
            if (na && yyjson_is_int(na)) out->ach_unlocked = yyjson_get_int(na);

            size_t cap = 0;
            append_ach_array(yyjson_obj_get(d, "vecHighlight"), &out->achs, &out->ach_count, &cap, true);
            append_ach_array(yyjson_obj_get(d, "vecAchievedHidden"), &out->achs, &out->ach_count, &cap, true);
            append_ach_array(yyjson_obj_get(d, "vecUnachieved"), &out->achs, &out->ach_count, &cap, false);
            break;
        }
    }
    yyjson_doc_free(doc);
}

void steam_detail_free(GameDetail *d) {
    if (!d) return;
    free(d->achs);
    memset(d, 0, sizeof(*d));
}

/* ---------- Process Spawning & Launchers ---------- */

static pid_t spawn_detached(char *const argv[], const char *cwd, char *const extra_env[], bool track_child) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        if (!track_child) {
            pid_t gpid = fork();
            if (gpid > 0) _exit(0);
            if (gpid < 0) _exit(1);
        }
        setsid();
        setpgid(0, 0);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        if (cwd && *cwd) {
            if (chdir(cwd) != 0) { /* keep current */ }
        }
        if (extra_env) {
            for (int i = 0; extra_env[i]; i++) putenv(extra_env[i]);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    if (!track_child) {
        int wst = 0;
        waitpid(pid, &wst, 0);
        return 0;
    }
    return pid;
}

static const ProtonTool *pick_proton(const SteamState *st, const Game *g) {
    if (!st || st->proton_count == 0) return NULL;
    const char *want = g->proton_name[0] ? g->proton_name : st->config.default_proton;
    if (want && *want && strcasecmp(want, "Auto") != 0 && strcasecmp(want, "Native") != 0) {
        for (size_t i = 0; i < st->proton_count; i++) {
            if (strcasecmp(st->protons[i].name, want) == 0 ||
                strcasecmp(st->protons[i].compat_id, want) == 0)
                return &st->protons[i];
        }
    }
    return &st->protons[0];
}

/* Split simple shell-style args string into malloc'd argv tokens */
static int split_args(const char *s, char *out[], int max_out) {
    int n = 0;
    const char *p = s;
    while (p && *p && n < max_out) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        char buf[512];
        size_t w = 0;
        char q = 0;
        while (*p) {
            if (q) {
                if (*p == q) { q = 0; p++; continue; }
                if (*p == '\\' && q == '"' && p[1]) p++;
            } else {
                if (isspace((unsigned char)*p)) break;
                if (*p == '"' || *p == '\'') { q = *p++; continue; }
                if (*p == '\\' && p[1]) p++;
            }
            if (w + 1 < sizeof(buf)) buf[w++] = *p;
            p++;
        }
        buf[w] = '\0';
        out[n++] = strdup(buf);
    }
    return n;
}

static bool launch_direct_impl(SteamState *st, Game *g, char *err, size_t err_sz) {
    char exe_path[PATH_MAX] = {0};
    char cwd[PATH_MAX] = {0};
    bool use_proton = false;

    if (g->is_nonsteam) {
        safe_copy(exe_path, sizeof(exe_path), g->nonsteam_exe);
        if (!file_exists(exe_path)) {
            snprintf(err, err_sz, "Executable not found: %s", exe_path);
            return false;
        }
        if (g->nonsteam_workdir[0] && dir_exists(g->nonsteam_workdir)) {
            safe_copy(cwd, sizeof(cwd), g->nonsteam_workdir);
        } else {
            char tmp[PATH_MAX];
            safe_copy(tmp, sizeof(tmp), exe_path);
            safe_copy(cwd, sizeof(cwd), dirname(tmp));
        }
        use_proton = ends_with_ci(exe_path, ".exe") || ends_with_ci(exe_path, ".bat") ||
                     ends_with_ci(exe_path, ".msi") ||
                     (g->proton_name[0] && strcasecmp(g->proton_name, "Native") != 0 &&
                      strcasecmp(g->proton_name, "Auto") != 0);
    } else {
        if (!g->install_dir[0] || !dir_exists(g->install_dir)) {
            snprintf(err, err_sz, "Install directory not found");
            return false;
        }
        safe_copy(cwd, sizeof(cwd), g->install_dir);

        bool force_proton = (g->proton_name[0] && strcasecmp(g->proton_name, "Auto") != 0 &&
                             strcasecmp(g->proton_name, "Native") != 0);
        char lin_try[PATH_MAX] = {0}, win_try[PATH_MAX] = {0};
        if (g->exe_linux[0]) path_join2(lin_try, sizeof(lin_try), g->install_dir, g->exe_linux);
        if (g->exe_win[0]) path_join2(win_try, sizeof(win_try), g->install_dir, g->exe_win);

        if (!force_proton && lin_try[0] && file_exists(lin_try)) {
            safe_copy(exe_path, sizeof(exe_path), lin_try);
            if (g->wd_linux[0]) {
                char wd_try[PATH_MAX];
                if (path_join2(wd_try, sizeof(wd_try), g->install_dir, g->wd_linux) && dir_exists(wd_try))
                    safe_copy(cwd, sizeof(cwd), wd_try);
            }
            use_proton = false;
        } else if (win_try[0] && file_exists(win_try)) {
            safe_copy(exe_path, sizeof(exe_path), win_try);
            if (g->wd_win[0]) {
                char wd_try[PATH_MAX];
                if (path_join2(wd_try, sizeof(wd_try), g->install_dir, g->wd_win) && dir_exists(wd_try))
                    safe_copy(cwd, sizeof(cwd), wd_try);
            }
            use_proton = true;
        } else {
            snprintf(err, err_sz, "Could not locate game binary in install dir");
            return false;
        }
    }

    const ProtonTool *pt = NULL;
    if (use_proton) {
        pt = pick_proton(st, g);
        if (!pt) {
            snprintf(err, err_sz, "No Proton runtime found in Steam");
            return false;
        }
    }

    /* Parse user launch_args into optional ENV=VAL prefix + trailing game args */
    char *user_toks[48];
    int n_utoks = split_args(g->launch_args, user_toks, 48);
    char *env_list[64];
    int n_env = 0;
    char *trail_args[48];
    int n_trail = 0;

    bool saw_cmd = false;
    for (int i = 0; i < n_utoks; i++) {
        if (strcmp(user_toks[i], "%command%") == 0) { saw_cmd = true; break; }
    }
    bool after_cmd = !saw_cmd;
    for (int i = 0; i < n_utoks; i++) {
        if (strcmp(user_toks[i], "%command%") == 0) { after_cmd = true; continue; }
        if (!after_cmd && strchr(user_toks[i], '=') != NULL && n_env < 48) {
            env_list[n_env++] = strdup(user_toks[i]);
        } else if (n_trail < 48) {
            trail_args[n_trail++] = strdup(user_toks[i]);
        }
    }

    /* Built-in Steam/Proton environment variables */
    char e_compat[PATH_MAX + 64], e_client[PATH_MAX + 64], e_appid[64], e_gameid[64];
    char e_shader[PATH_MAX + 64], e_mesa[PATH_MAX + 64];
    char pfx_dir[PATH_MAX] = {0}, shader_dir[PATH_MAX + 32] = {0};

    if (use_proton) {
        if (g->is_nonsteam) {
            safe_copy(pfx_dir, sizeof(pfx_dir), g->nonsteam_prefix);
            snprintf(shader_dir, sizeof(shader_dir), "%s/shadercache", pfx_dir);
        } else {
            snprintf(pfx_dir, sizeof(pfx_dir), "%s/steamapps/compatdata/%u", st->steam_root, g->appid);
            snprintf(shader_dir, sizeof(shader_dir), "%s/steamapps/shadercache/%u", st->steam_root, g->appid);
        }
        mkdir_p(pfx_dir);
        mkdir_p(shader_dir);

        snprintf(e_compat, sizeof(e_compat), "STEAM_COMPAT_DATA_PATH=%s", pfx_dir);
        snprintf(e_client, sizeof(e_client), "STEAM_COMPAT_CLIENT_INSTALL_PATH=%s", st->steam_root);
        snprintf(e_appid, sizeof(e_appid), "STEAM_COMPAT_APP_ID=%u", g->is_nonsteam ? 0u : g->appid);
        snprintf(e_gameid, sizeof(e_gameid), "SteamAppId=%u", g->is_nonsteam ? 0u : g->appid);
        snprintf(e_shader, sizeof(e_shader), "STEAM_COMPAT_SHADER_PATH=%s", shader_dir);
        snprintf(e_mesa, sizeof(e_mesa), "MESA_SHADER_CACHE_DIR=%s", shader_dir);
        env_list[n_env++] = strdup(e_compat);
        env_list[n_env++] = strdup(e_client);
        env_list[n_env++] = strdup(e_appid);
        env_list[n_env++] = strdup(e_gameid);
        env_list[n_env++] = strdup(e_shader);
        env_list[n_env++] = strdup(e_mesa);
    }
    if (g->use_mangohud && st->has_mangohud && n_env < 62) {
        env_list[n_env++] = strdup("MANGOHUD=1");
    }
    env_list[n_env] = NULL;

    /* Assemble argv */
    char *argv[96];
    int argc = 0;
    if (g->use_gamescope && st->has_gamescope) {
        argv[argc++] = "gamescope";
        argv[argc++] = "-f";
        argv[argc++] = "--";
    }
    if (g->use_gamemode && st->has_gamemode) {
        argv[argc++] = "gamemoderun";
    }
    if (use_proton) {
        if (st->runtime_v4_entry[0]) {
            argv[argc++] = st->runtime_v4_entry;
            argv[argc++] = "--verb=run";
            argv[argc++] = "--";
        }
        argv[argc++] = (char *)pt->proton_bin;
        argv[argc++] = "run";
        argv[argc++] = exe_path;
    } else {
        argv[argc++] = exe_path;
    }

    /* Append appinfo default args if any */
    char *def_toks[16];
    int n_def = 0;
    if (!g->is_nonsteam) {
        const char *da = use_proton ? g->args_win : g->args_linux;
        if (da && *da) n_def = split_args(da, def_toks, 16);
        for (int i = 0; i < n_def && argc < 90; i++) argv[argc++] = def_toks[i];
    }
    for (int i = 0; i < n_trail && argc < 94; i++) argv[argc++] = trail_args[i];
    argv[argc] = NULL;

    pid_t pid = spawn_detached(argv, cwd, env_list, true);

    for (int i = 0; i < n_utoks; i++) free(user_toks[i]);
    for (int i = 0; i < n_def; i++) free(def_toks[i]);
    for (int i = 0; i < n_trail; i++) free(trail_args[i]);
    for (int i = 0; i < n_env; i++) free(env_list[i]);

    if (pid <= 0) {
        snprintf(err, err_sz, "Failed to spawn game process");
        return false;
    }

    st->running_direct_pid = pid;
    st->running_direct_appid = g->appid;
    st->running_appid = g->appid;
    g->is_running = true;
    g->last_played = (int64_t)time(NULL);
    if (g->is_nonsteam && !g->from_steam_shortcuts) save_nonsteam_json(st);
    return true;
}

/* ---------- Delegated Cgroup v2 Isolation & Webhelper Freeze/Thaw ---------- */

static bool write_text_file(const char *path, const char *text) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t len = strlen(text);
    ssize_t w = write(fd, text, len);
    close(fd);
    return w == (ssize_t)len;
}

static void get_cg_meta_path(char *out, size_t cap) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) rt = "/tmp";
    snprintf(out, cap, "%s/wlplay-steam.cgroup", rt);
}

int steam_cg_exec(int argc, char **argv) {
    int idx = 0;
    if (idx < argc && strcmp(argv[idx], "--") == 0) idx++;
    if (idx >= argc || !argv[idx] || !argv[idx][0]) return 2;

    FILE *f = fopen("/proc/self/cgroup", "r");
    if (f) {
        char line[PATH_MAX];
        char rel[PATH_MAX - 128] = {0};
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "0::", 3) == 0) {
                char *p = line + 3;
                size_t l = strlen(p);
                while (l > 0 && (p[l - 1] == '\n' || p[l - 1] == '\r')) p[--l] = '\0';
                safe_copy(rel, sizeof(rel), p);
                break;
            }
        }
        fclose(f);

        if (rel[0] == '/') {
            char cg_root[PATH_MAX - 64];
            char cg_steam[PATH_MAX], cg_game[PATH_MAX];
            char procs_p[PATH_MAX + 32], ctrl_p[PATH_MAX + 32], recl_p[PATH_MAX + 32];
            snprintf(cg_root, sizeof(cg_root), "/sys/fs/cgroup%s", rel);
            snprintf(cg_steam, sizeof(cg_steam), "%s/steam", cg_root);
            snprintf(cg_game, sizeof(cg_game), "%s/game", cg_root);
            (void)mkdir(cg_steam, 0755);
            (void)mkdir(cg_game, 0755);

            snprintf(procs_p, sizeof(procs_p), "%s/cgroup.procs", cg_steam);
            snprintf(ctrl_p, sizeof(ctrl_p), "%s/cgroup.subtree_control", cg_root);
            snprintf(recl_p, sizeof(recl_p), "%s/memory.reclaim", cg_steam);

            char pid_s[32];
            snprintf(pid_s, sizeof(pid_s), "%d\n", (int)getpid());
            if (write_text_file(procs_p, pid_s)) {
                (void)write_text_file(ctrl_p, "+memory\n");
                if (access(recl_p, W_OK) == 0) {
                    char meta[PATH_MAX - 32], tmp[PATH_MAX];
                    get_cg_meta_path(meta, sizeof(meta));
                    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", meta, (int)getpid());
                    int mfd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
                    if (mfd >= 0) {
                        size_t rl = strlen(cg_root);
                        bool ok = (write(mfd, cg_root, rl) == (ssize_t)rl && write(mfd, "\n", 1) == 1);
                        close(mfd);
                        if (ok) {
                            if (rename(tmp, meta) != 0) unlink(tmp);
                        } else {
                            unlink(tmp);
                        }
                    }
                }
            }
        }
    }

    execvp(argv[idx], &argv[idx]);
    _exit(127);
}

bool steam_read_cgroup_path(char *out, size_t cap) {
    if (!out || cap < 32) return false;
    out[0] = '\0';
    char meta[PATH_MAX];
    get_cg_meta_path(meta, sizeof(meta));
    FILE *f = fopen(meta, "r");
    if (!f) return false;
    char buf[PATH_MAX - 64] = {0};
    bool got = (fgets(buf, sizeof(buf), f) != NULL);
    fclose(f);
    if (!got) return false;
    size_t l = strlen(buf);
    while (l > 0 && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = '\0';
    if (strncmp(buf, "/sys/fs/cgroup/", 15) != 0) return false;

    char p1[PATH_MAX], p2[PATH_MAX];
    snprintf(p1, sizeof(p1), "%s/steam/cgroup.procs", buf);
    snprintf(p2, sizeof(p2), "%s/game/cgroup.procs", buf);
    if (access(p1, R_OK | W_OK) != 0 || access(p2, W_OK) != 0) return false;
    safe_copy(out, cap, buf);
    return true;
}

static int signal_webhelpers(int sig) {
    DIR *d = opendir("/proc");
    if (!d) return 0;
    uid_t me = getuid();
    int count = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        char *end = NULL;
        long pid = strtol(de->d_name, &end, 10);
        if (!end || *end != '\0' || pid <= 1) continue;

        char pdir[64], cpath[80];
        snprintf(pdir, sizeof(pdir), "/proc/%ld", pid);
        struct stat st;
        if (stat(pdir, &st) != 0 || st.st_uid != me) continue;

        snprintf(cpath, sizeof(cpath), "/proc/%ld/comm", pid);
        FILE *f = fopen(cpath, "r");
        if (!f) continue;
        char comm[64] = {0};
        if (fgets(comm, sizeof(comm), f)) {
            size_t l = strlen(comm);
            while (l > 0 && (comm[l - 1] == '\n' || comm[l - 1] == '\r')) comm[--l] = '\0';
            if (strcmp(comm, "steamwebhelper") == 0) {
                if (kill((pid_t)pid, sig) == 0) count++;
            }
        }
        fclose(f);
    }
    closedir(d);
    return count;
}

int steam_freeze_webhelpers(void) {
    return signal_webhelpers(SIGSTOP);
}

int steam_thaw_webhelpers(void) {
    return signal_webhelpers(SIGCONT);
}

static void terminate_existing_watch(void) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) rt = "/tmp";
    char lpath[PATH_MAX];
    snprintf(lpath, sizeof(lpath), "%s/wlplay-watch.lock", rt);
    int fd = open(lpath, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;

    if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
        flock(fd, LOCK_UN);
        close(fd);
        return;
    }

    char buf[64] = {0};
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    long pid = (n > 0) ? strtol(buf, NULL, 10) : -1;
    if (pid > 1 && (pid_t)pid != getpid()) {
        /* Verify PID is actually a wlplay --watch process before signaling */
        char cmdp[80], cmd[512] = {0};
        snprintf(cmdp, sizeof(cmdp), "/proc/%ld/cmdline", pid);
        int cfd = open(cmdp, O_RDONLY | O_CLOEXEC);
        if (cfd >= 0) {
            ssize_t cn = read(cfd, cmd, sizeof(cmd) - 1);
            close(cfd);
            bool is_watch = false;
            for (ssize_t i = 0; i < cn; i++) {
                if (cmd[i] == '\0') cmd[i] = ' ';
            }
            if (cn > 0 && strstr(cmd, "--watch") != NULL) is_watch = true;
            if (is_watch) {
                kill((pid_t)pid, SIGTERM);
                for (int tries = 0; tries < 10; tries++) {
                    if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
                        flock(fd, LOCK_UN);
                        break;
                    }
                    struct timespec ts = { .tv_sec = 0, .tv_nsec = 20000000L };
                    nanosleep(&ts, NULL);
                }
            }
        }
    }
    close(fd);
}

static void spawn_steam_cold(char *const steam_argv[], char *const steam_env[]) {
    static unsigned int unit_seq = 0;
    char self_exe[PATH_MAX] = {0};
    ssize_t slen = readlink("/proc/self/exe", self_exe, sizeof(self_exe) - 1);
    if (slen > 0 && is_exec_file("/usr/bin/systemd-run")) {
        self_exe[slen] = '\0';
        char unit_arg[64];
        snprintf(unit_arg, sizeof(unit_arg), "--unit=wlplay-steam-%d-%u", (int)getpid(), ++unit_seq);

        char *wrapped[40];
        int n = 0;
        wrapped[n++] = "/usr/bin/systemd-run";
        wrapped[n++] = "--user";
        wrapped[n++] = "--scope";
        wrapped[n++] = "--collect";
        wrapped[n++] = unit_arg;
        wrapped[n++] = "-p";
        wrapped[n++] = "Delegate=yes";
        wrapped[n++] = "-p";
        wrapped[n++] = "MemoryAccounting=yes";
        wrapped[n++] = "--";
        wrapped[n++] = self_exe;
        wrapped[n++] = "--steam-cg-exec";
        wrapped[n++] = "--";
        for (int i = 0; steam_argv[i] && n < 39; i++) wrapped[n++] = steam_argv[i];
        wrapped[n] = NULL;
        spawn_detached(wrapped, NULL, steam_env, false);
        return;
    }
    spawn_detached(steam_argv, NULL, steam_env, false);
}

bool steam_launch_game(SteamState *st, Game *g, char *err, size_t err_sz) {
    if (!st || !g) return false;
    if (err && err_sz) err[0] = '\0';

    if (g->is_nonsteam || g->launch_mode == LAUNCH_DIRECT) {
        return launch_direct_impl(st, g, err, err_sz);
    }

    /* Replace any prior game watcher and wake steamwebhelper before sending -applaunch */
    terminate_existing_watch();
    steam_thaw_webhelpers();

    /* Steam Silent Launch (true -silent without +open so Steam never forces the Store window open) */
    char appid_s[32];
    snprintf(appid_s, sizeof(appid_s), "%u", g->appid);
    /* If NetworkManager is not running, bypass Steam's broken libnm check that stalls WaitingForNetwork 12-23s */
    char *nm_bypass_env[] = { "DBUS_SYSTEM_BUS_ADDRESS=unix:path=/dev/null", NULL };
    char *const *steam_env = dir_exists("/run/NetworkManager") ? NULL : nm_bypass_env;

    if (steam_is_process_running(st)) {
        char *argv[] = { "steam", "-silent", "-applaunch", appid_s, NULL };
        spawn_detached(argv, NULL, NULL, false);
    } else {
        char *argv[] = {
            "steam", "-silent", "-nofriendsui", "-noverifyfiles",
            "-nobootstrapperupdate", "-skipinitialbootstrap",
            "-no-child-update-ui", "-cef-disable-gpu",
            "-applaunch", appid_s, NULL
        };
        spawn_steam_cold(argv, steam_env);
    }

    /* Always spawn transient wlplay --watch <appid> for Steam Silent launches so it isolates
     * the game into $CG/game, freezes + reclaims idle steamwebhelper into zram0 while playing,
     * thaws immediately on exit, and optionally auto-closes Steam after Cloud sync. */
    char self_exe[PATH_MAX] = {0};
    ssize_t n = readlink("/proc/self/exe", self_exe, sizeof(self_exe) - 1);
    if (n > 0) {
        self_exe[n] = '\0';
        if (g->auto_close_steam) {
            char *wargv[] = { self_exe, "--watch", appid_s, NULL };
            spawn_detached(wargv, NULL, NULL, false);
        } else {
            char *wargv[] = { self_exe, "--watch", appid_s, "--no-autoclose", NULL };
            spawn_detached(wargv, NULL, NULL, false);
        }
    }

    g->last_played = (int64_t)time(NULL);
    return true;
}

bool steam_stop_game(SteamState *st, const Game *g, char *err, size_t err_sz) {
    if (!st || !g) return false;
    if (st->running_direct_pid > 0 && st->running_direct_appid == g->appid) {
        kill(-st->running_direct_pid, SIGTERM);
        return true;
    }
    if (err && err_sz) snprintf(err, err_sz, "Close the game window or use Shutdown Steam");
    return false;
}

void steam_uri_action(const SteamState *st, const char *uri, bool silent) {
    if (!uri || !*uri) return;
    steam_thaw_webhelpers();
    char *nm_bypass_env[] = { "DBUS_SYSTEM_BUS_ADDRESS=unix:path=/dev/null", NULL };
    char *const *steam_env = dir_exists("/run/NetworkManager") ? NULL : nm_bypass_env;
    bool running = st ? steam_is_process_running(st) : false;
    if (silent) {
        if (!running) {
            char *argv[] = {
                "steam", "-silent", "-nofriendsui", "-noverifyfiles",
                "-nobootstrapperupdate", "-skipinitialbootstrap",
                "-no-child-update-ui", "-cef-disable-gpu",
                (char *)uri, NULL
            };
            spawn_steam_cold(argv, steam_env);
        } else {
            char *argv[] = { "steam", "-silent", (char *)uri, NULL };
            spawn_detached(argv, NULL, NULL, false);
        }
    } else {
        char *argv[] = { "steam", (char *)uri, NULL };
        if (!running && st) spawn_steam_cold(argv, steam_env);
        else spawn_detached(argv, NULL, steam_env, false);
    }
}

void steam_open_url_browser(const char *url) {
    if (!url || !*url) return;
    if (is_exec_file("/usr/bin/helium-browser")) {
        char *argv[] = { "helium-browser", (char *)url, NULL };
        spawn_detached(argv, NULL, NULL, false);
    } else {
        char *argv[] = { "xdg-open", (char *)url, NULL };
        spawn_detached(argv, NULL, NULL, false);
    }
}

void steam_shutdown(void) {
    if (steam_thaw_webhelpers() > 0) {
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 50000000L };
        nanosleep(&ts, NULL);
    }
    char *argv[] = { "steam", "-shutdown", NULL };
    spawn_detached(argv, NULL, NULL, false);
}

static int unlink_cb(const char *fpath, const struct stat *sb, int typeflag, struct FTW *ftwbuf) {
    (void)sb;
    if (ftwbuf->level == 0) return 0; /* keep root shadercache/<appid> dir */
    if (typeflag == FTW_DP) rmdir(fpath);
    else unlink(fpath);
    return 0;
}

bool steam_clear_shadercache(const SteamState *st, const Game *g, uint64_t *freed_bytes) {
    if (freed_bytes) *freed_bytes = 0;
    if (!st || !g || g->is_nonsteam) return false;
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s/steamapps/shadercache/%u", st->steam_root, g->appid);
    if (!dir_exists(dir)) return true;
    uint64_t before = dir_size_bytes(dir);
    nftw(dir, unlink_cb, 16, FTW_DEPTH | FTW_PHYS);
    if (freed_bytes) *freed_bytes = before;
    return true;
}

void steam_open_in_wlfm(const char *path) {
    if (!path || !*path || !dir_exists(path)) return;
    char *argv[] = { "wlfm", (char *)path, NULL };
    spawn_detached(argv, NULL, NULL, false);
}

/* ---------- Low-Bloat Steam Trimmer ---------- */

bool steam_apply_low_bloat(SteamState *st, char *msg, size_t msg_sz) {
    if (!st) return false;
    if (steam_is_process_running(st)) {
        snprintf(msg, msg_sz, "Shutdown Steam first so it does not overwrite localconfig.vdf");
        return false;
    }
    if (st->account_id == 0) {
        snprintf(msg, msg_sz, "No Steam account found in loginusers.vdf");
        return false;
    }
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/userdata/%u/config/localconfig.vdf", st->steam_root, st->account_id);
    VdfNode *root = vdf_parse_file(path);
    if (!root) {
        snprintf(msg, msg_sz, "Failed to parse localconfig.vdf");
        return false;
    }

    VdfNode *store = vdf_ensure_section(root, "UserLocalConfigStore");
    if (!store) { vdf_free(root); snprintf(msg, msg_sz, "Malformed localconfig.vdf"); return false; }

    VdfNode *sys = vdf_ensure_section(store, "system");
    if (sys) {
        vdf_set_str(sys, "EnableGameOverlay", "0");
        vdf_set_str(sys, "InGameOverlayRestoreBrowserTabs", "0");
    }
    vdf_set_str(store, "LibraryLowPerfMode", "1");
    vdf_set_str(store, "LibraryLowBandwidthMode", "1");
    vdf_set_str(store, "EnableAnimatedAvatars", "0");

    VdfNode *wv = vdf_ensure_section(store, "WebViews");
    if (wv) {
        vdf_set_str(wv, "GPUWebViews", "0");
        vdf_set_str(wv, "H264HWAccel", "0");
    }
    VdfNode *gr = vdf_ensure_section(store, "GameRecording");
    if (gr) {
        vdf_set_str(gr, "BackgroundRecordingMode", "0");
    }
    VdfNode *sw = vdf_ensure_section(store, "Software");
    VdfNode *vl = sw ? vdf_ensure_section(sw, "Valve") : NULL;
    VdfNode *sm = vl ? vdf_ensure_section(vl, "Steam") : NULL;
    if (sm) {
        vdf_set_str(sm, "SmallMode", "1");
    }

    bool ok = vdf_write_file(root, path);
    vdf_free(root);
    if (!ok) {
        snprintf(msg, msg_sz, "Failed to write localconfig.vdf");
        return false;
    }

    /* Disable Steam Shader Pre-Caching in config.vdf (stops ProcessingShaderCache from unhiding Library) */
    char cpath[PATH_MAX];
    snprintf(cpath, sizeof(cpath), "%s/config/config.vdf", st->steam_root);
    VdfNode *croot = vdf_parse_file(cpath);
    if (croot) {
        VdfNode *ics = vdf_ensure_section(croot, "InstallConfigStore");
        VdfNode *csw = ics ? vdf_ensure_section(ics, "Software") : NULL;
        VdfNode *cvl = csw ? vdf_ensure_section(csw, "Valve") : NULL;
        VdfNode *csm = cvl ? vdf_ensure_section(cvl, "Steam") : NULL;
        VdfNode *scm = csm ? vdf_ensure_section(csm, "ShaderCacheManager") : NULL;
        if (scm) {
            vdf_set_str(scm, "DisableShaderCache", "1");
            vdf_write_file(croot, cpath);
        }
        vdf_free(croot);
    }

    /* Also remove Steam autostart desktop file if present */
    const char *home = getenv("HOME");
    if (home) {
        char auto_p[PATH_MAX];
        snprintf(auto_p, sizeof(auto_p), "%s/.config/autostart/steam.desktop", home);
        unlink(auto_p);
    }

    st->config.low_bloat_applied = true;
    st->steam_low_bloat_verified = true;
    steam_save_config(st);
    snprintf(msg, msg_sz, "Low-bloat Steam profile applied (Overlay, GPU WebViews, Shader Pre-Cache disabled)");
    return true;
}

/* ---------- Non-Steam CRUD & Collections ---------- */

bool steam_add_or_update_nonsteam(SteamState *st, uint32_t edit_appid,
                                  const char *name, const char *exe, const char *workdir,
                                  const char *proton_name, const char *launch_args,
                                  bool use_gamemode, bool use_mangohud, bool use_gamescope,
                                  uint32_t *out_appid) {
    if (!st || !name || !*name || !exe || !*exe) return false;
    uint32_t id = edit_appid;
    if (id == 0) {
        id = 0x80000000u | (fnv1a_32(name) & 0x7fffffffu);
        while (steam_find_game(st, id) != NULL) id++;
    }
    Game *g = steam_ensure_game(st, id);
    if (!g) return false;

    g->is_nonsteam = true;
    g->from_steam_shortcuts = false;
    g->is_installed = true;
    g->launch_mode = LAUNCH_DIRECT;
    safe_copy(g->name, sizeof(g->name), name);
    safe_copy(g->developer, sizeof(g->developer), "Non-Steam");
    safe_copy(g->nonsteam_exe, sizeof(g->nonsteam_exe), exe);
    if (workdir && *workdir) {
        safe_copy(g->nonsteam_workdir, sizeof(g->nonsteam_workdir), workdir);
    } else {
        char tmp[PATH_MAX];
        safe_copy(tmp, sizeof(tmp), exe);
        safe_copy(g->nonsteam_workdir, sizeof(g->nonsteam_workdir), dirname(tmp));
    }
    safe_copy(g->install_dir, sizeof(g->install_dir), g->nonsteam_workdir);
    if (!g->nonsteam_prefix[0]) {
        char slug[64];
        make_slug(name, slug, sizeof(slug));
        snprintf(g->nonsteam_prefix, sizeof(g->nonsteam_prefix), "%s/%s", st->prefixes_dir, slug);
    }
    safe_copy(g->proton_name, sizeof(g->proton_name), proton_name ? proton_name : "");
    safe_copy(g->launch_args, sizeof(g->launch_args), launch_args ? launch_args : "");
    g->use_gamemode = use_gamemode;
    g->use_mangohud = use_mangohud;
    g->use_gamescope = use_gamescope;
    g->is_linux_native = !ends_with_ci(exe, ".exe") && !ends_with_ci(exe, ".bat") && !ends_with_ci(exe, ".msi");

    if (out_appid) *out_appid = id;
    return save_nonsteam_json(st);
}

bool steam_remove_nonsteam(SteamState *st, uint32_t appid) {
    if (!st) return false;
    for (size_t i = 0; i < st->game_count; i++) {
        if (st->games[i].appid == appid && st->games[i].is_nonsteam && !st->games[i].from_steam_shortcuts) {
            memmove(&st->games[i], &st->games[i + 1], (st->game_count - i - 1) * sizeof(Game));
            st->game_count--;
            return save_nonsteam_json(st);
        }
    }
    return false;
}

void steam_toggle_favorite(SteamState *st, Game *g) {
    if (!st || !g) return;
    g->is_favorite = !g->is_favorite;
    if (g->is_nonsteam && !g->from_steam_shortcuts) save_nonsteam_json(st);
    else steam_save_config(st);
}

bool steam_create_collection(SteamState *st, const char *name) {
    if (!st || !name || !*name) return false;
    char slug[48], id[64];
    make_slug(name, slug, sizeof(slug));
    snprintf(id, sizeof(id), "local.%s.%04x", slug, fnv1a_32(name) & 0xffffu);
    Collection *c = ensure_collection(st, id, name, false);
    if (!c) return false;
    if (st->col_count > 1) qsort(st->collections, st->col_count, sizeof(Collection), cmp_collections);
    return steam_save_config(st);
}

void steam_toggle_collection(SteamState *st, size_t col_idx, uint32_t appid) {
    if (!st || col_idx >= st->col_count) return;
    Collection *c = &st->collections[col_idx];
    if (c->is_steam_cloud) return;
    for (size_t i = 0; i < c->count; i++) {
        if (c->appids[i] == appid) {
            memmove(&c->appids[i], &c->appids[i + 1], (c->count - i - 1) * sizeof(uint32_t));
            c->count--;
            steam_save_config(st);
            return;
        }
    }
    col_add_appid(c, appid);
    steam_save_config(st);
}
