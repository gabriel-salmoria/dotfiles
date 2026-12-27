#ifndef WLFM_THUMBS_H
#define WLFM_THUMBS_H

#include <cairo.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

typedef struct ThumbPool ThumbPool;

ThumbPool *thumbs_create(void);
void thumbs_destroy(ThumbPool *tp);

int thumbs_get_eventfd(const ThumbPool *tp);
void thumbs_drain_eventfd(ThumbPool *tp);

/* Cancels any pending requests from a previous directory or zoom level. */
void thumbs_invalidate_queue(ThumbPool *tp);

/* True if MIME is supported for thumbnail generation (JPEG/PNG/WebP/SVG/Video). */
bool thumbs_supported_mime(const char *mime);

/* Looks up a ready thumbnail in RAM (or queues async decode if missing).
 * Returns borrowed ARGB32 cairo_surface_t* (caller must NOT destroy) or NULL if still loading. */
cairo_surface_t *thumbs_get_or_request(ThumbPool *tp, const char *path, const char *mime,
                                       off_t size, time_t mtime, int target_px, int priority);

/* Transfers completed decoded thumbnails from worker pool into main-thread Cairo cache.
 * Returns true if at least one new thumbnail became ready (triggering redraw). */
bool thumbs_harvest(ThumbPool *tp);

/* Disk thumbnail cache size stats & clear (for Settings). */
void thumbs_cache_stats(const ThumbPool *tp, uint64_t *bytes_out, int *files_out);
void thumbs_clear_cache(ThumbPool *tp);

#endif
