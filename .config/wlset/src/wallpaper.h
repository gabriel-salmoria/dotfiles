#ifndef WLSET_WALLPAPER_H
#define WLSET_WALLPAPER_H

#include <cairo.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>

#define MAX_WALLPAPERS 256
#define WALL_LRU_MAX   48

typedef struct {
    char name[128];
    char path[PATH_MAX];
    char thumb_path[PATH_MAX];
    int64_t mtime;
    int64_t size;
    cairo_surface_t *surf;
    uint64_t last_use;
    bool thumb_queued;
    bool thumb_failed;
} WallItem;

typedef struct WallStore WallStore;

WallStore *wall_store_create(void);
void wall_store_destroy(WallStore *ws);

int wall_store_get_fd(const WallStore *ws);
bool wall_store_drain_ready(WallStore *ws);

void wall_store_rescan(WallStore *ws);
void wall_store_refresh_active(WallStore *ws);

int wall_store_count(const WallStore *ws);
const WallItem *wall_store_item(const WallStore *ws, int idx);
int wall_store_active_idx(const WallStore *ws);
const char *wall_store_active_path(const WallStore *ws);

cairo_surface_t *wall_store_get_thumb(WallStore *ws, int idx);
bool wall_store_apply(WallStore *ws, int idx, const char *fit_mode);
bool wall_store_delete(WallStore *ws, int idx);
void wall_store_preview_lock(void);

#endif
