#ifndef WLFM_ICONS_H
#define WLFM_ICONS_H

#include <cairo.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct IconCache IconCache;

IconCache *icons_create(void);
void icons_destroy(IconCache *ic);

/* Returns a borrowed ARGB32 cairo_surface_t* rasterized at exact px x px (cached in RAM + disk).
 * Caller must NOT destroy the returned surface. */
cairo_surface_t *icons_get(IconCache *ic, const char *icon_name, int px);

/* Resolves best icon name for a directory (Desktop/Documents/Downloads/Music/Pictures/Videos/Games/etc)
 * or MIME type (e.g. "application/pdf", "text/x-csrc", "image/png"). */
const char *icons_name_for_dir(const char *full_path, const char *basename);
const char *icons_name_for_mime(const char *mime, const char *basename, bool is_exec);

#endif
