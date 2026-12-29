#ifndef WLSPOT_COVERS_H
#define WLSPOT_COVERS_H

#include <cairo.h>
#include <stdbool.h>

typedef struct CoverCache CoverCache;

CoverCache *covers_create(void);
void covers_destroy(CoverCache *cc);

int covers_get_fd(const CoverCache *cc);
/* Drains completed cover decodes into the main-thread Cairo LRU cache; returns true if redraw needed. */
bool covers_pump(CoverCache *cc);

/* Returns cached Cairo surface at exact target_px square, or NULL while queuing async fetch. */
cairo_surface_t *covers_get(CoverCache *cc, const char *url, int target_px);

/* Asynchronously removes cached JPEG files on disk to reclaim storage. */
void covers_clear_disk(CoverCache *cc);

#endif
