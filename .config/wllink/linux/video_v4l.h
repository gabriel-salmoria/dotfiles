#ifndef WLLINK_VIDEO_V4L_H
#define WLLINK_VIDEO_V4L_H

#include "proto.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

typedef struct VideoV4l VideoV4l;

VideoV4l *video_v4l_create(void);
void video_v4l_destroy(VideoV4l *v);

/* Dynamically hotplugs /dev/videoN ("Phone Camera") via /dev/v4l2loopback in standby (0 extra
 * processes, 0 extra threads, ~0 KiB userspace RAM). When disabled, removes /dev/videoN cleanly. */
bool video_v4l_start(VideoV4l *v, int width, int height);
void video_v4l_stop(VideoV4l *v);
bool video_v4l_active(const VideoV4l *v);
int  video_v4l_dev_nr(const VideoV4l *v); /* returns e.g. 10 for /dev/video10, or -1 */

/* On-demand wllink-cam decoder child lifecycle (spawned ONLY while an app reads /dev/videoN): */
bool video_v4l_wake_worker(VideoV4l *v);
void video_v4l_sleep_worker(VideoV4l *v);
void video_v4l_on_child_exit(VideoV4l *v, pid_t pid);

/* Worker-side attach to inherited v4l_fd (used exclusively by wllink-cam child binary): */
bool video_v4l_attach_fd(VideoV4l *v, int v4l_fd, int width, int height);

/* Consumer-usage notification for on-demand camera standby (poll with POLLPRI!).
 * video_v4l_poll_usage() returns 1 = consumer streaming, 0 = no consumers, -1 = no change. */
int  video_v4l_event_fd(const VideoV4l *v);
int  video_v4l_poll_usage(VideoV4l *v);

/* Feed one complete H.264 Annex-B access unit + CW rotation (0=0°, 1=90°, 2=180°, 3=270°) */
void video_v4l_push_h264(VideoV4l *v, const uint8_t *nalu, size_t len, uint8_t rot);

#endif
