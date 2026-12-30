#ifndef WLPLAY_COVERS_H
#define WLPLAY_COVERS_H

#include <cairo.h>
#include <stdbool.h>

typedef struct CoverCache CoverCache;

CoverCache *covers_create(void);
void covers_destroy(CoverCache *cc);

int covers_get_fd(const CoverCache *cc);
bool covers_pump(CoverCache *cc);

/* Async lookup: returns cached Cairo surface (tw x th physical px) or NULL while worker decodes. */
cairo_surface_t *covers_get(CoverCache *cc, const char *path, int tw, int th);

/* Sync decode for offscreen --render-shot testing (bypasses async queue). */
cairo_surface_t *covers_get_sync(CoverCache *cc, const char *path, int tw, int th);

#endif
