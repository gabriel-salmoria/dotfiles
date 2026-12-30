#ifndef WLPLAY_VDF_H
#define WLPLAY_VDF_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct VdfNode VdfNode;

struct VdfNode {
    char *key;
    bool is_section;
    char *val;
    VdfNode **children;
    size_t n_children;
    size_t cap_children;
};

/* Text VDF (ACF / localconfig.vdf / loginusers.vdf / libraryfolders.vdf / config.vdf) */
VdfNode *vdf_parse_str(const char *text);
VdfNode *vdf_parse_file(const char *path);
void vdf_free(VdfNode *node);

VdfNode *vdf_find(const VdfNode *node, const char *key);
VdfNode *vdf_find_path(const VdfNode *root, const char *dot_path);
const char *vdf_str(const VdfNode *node, const char *key, const char *def);
int64_t vdf_i64(const VdfNode *node, const char *key, int64_t def);
uint64_t vdf_u64(const VdfNode *node, const char *key, uint64_t def);

VdfNode *vdf_ensure_section(VdfNode *parent, const char *key);
bool vdf_set_str(VdfNode *parent, const char *key, const char *val);
bool vdf_write_file(const VdfNode *root, const char *path);

/* Binary sharded appinfo_XX.vdf */
typedef struct {
    uint32_t appid;
    char name[192];
    char type[32];
    char oslist[64];
    char developer[128];
    char publisher[128];
    char exe_linux[256];
    char args_linux[256];
    char wd_linux[256];
    char exe_win[256];
    char args_win[256];
    char wd_win[256];
} AppInfoMeta;

typedef void (*AppInfoCb)(const AppInfoMeta *meta, void *ud);
int vdf_parse_appinfo_shard(const char *path, AppInfoCb cb, void *ud);

/* Binary shortcuts.vdf (existing Steam non-Steam games) */
typedef struct {
    uint32_t appid;
    char name[192];
    char exe[PATH_MAX];
    char start_dir[PATH_MAX];
    char launch_opts[512];
    char icon[PATH_MAX];
} SteamShortcut;

int vdf_parse_shortcuts(const char *path, SteamShortcut **out_arr, size_t *out_count);

#endif
