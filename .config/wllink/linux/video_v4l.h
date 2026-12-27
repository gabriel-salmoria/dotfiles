#ifndef WLLINK_VIDEO_V4L_H
#define WLLINK_VIDEO_V4L_H

#include "proto.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct VideoV4l VideoV4l;

VideoV4l *video_v4l_create(void);
void video_v4l_destroy(VideoV4l *v);

/* Dynamically hotplugs /dev/videoN ("Phone Camera") via /dev/v4l2loopback + spawns HW H.264 decoder.
 * When disabled, closes & removes /dev/videoN immediately (0 idle threads, 0 dead cameras!). */
bool video_v4l_start(VideoV4l *v, int width, int height);
void video_v4l_stop(VideoV4l *v);
bool video_v4l_active(const VideoV4l *v);
int  video_v4l_dev_nr(const VideoV4l *v); /* returns e.g. 10 for /dev/video10, or -1 */

/* Feed one complete H.264 Annex-B access unit + CW rotation (0=0°, 1=90°, 2=180°, 3=270°) */
void video_v4l_push_h264(VideoV4l *v, const uint8_t *nalu, size_t len, uint8_t rot);

#endif
