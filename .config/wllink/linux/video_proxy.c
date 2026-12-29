#define _GNU_SOURCE
#include "video_v4l.h"
#include <linux/types.h>
#include "v4l2loopback.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/videodev2.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef V4L2_EVENT_PRI_CLIENT_USAGE
#define V4L2LOOPBACK_EVENT_BASE   (V4L2_EVENT_PRIVATE_START)
#define V4L2LOOPBACK_EVENT_OFFSET 0x08E00000U
#define V4L2_EVENT_PRI_CLIENT_USAGE \
    (V4L2LOOPBACK_EVENT_BASE + V4L2LOOPBACK_EVENT_OFFSET + 1U)
struct v4l2_event_client_usage {
    __u32 count;
};
#endif

/*
 * True zero-overhead V4L2 loopback keeper + on-demand wllink-cam proxy:
 *
 * 1. Standby (Phone Camera ON, no app reading /dev/videoN):
 *    - wllink-d holds ONLY ctl_fd + v4l_fd (2 FDs, ~0 KiB userspace RAM, 0 threads, 0 wakeups).
 *    - /dev/videoN ("Phone Camera") is registered and immediately visible to OBS/browsers/wlcam.
 *    - wllink-cam is NOT running at all (0 MiB FFmpeg RAM!).
 *
 * 2. Active (an app opens /dev/videoN -> V4L2_EVENT_PRI_CLIENT_USAGE count > 0):
 *    - wllink-d writes 1 instant dark frame, forks+execs wllink-cam inheriting v4l_fd on FD 3
 *      (shares the exact same kernel v4l2_fh writer handle; zero /dev/videoN teardown!),
 *      and wakes Android Camera2 in parallel (48 ms SW decode init finishes ~150-250 ms before
 *      Android's first H.264 IDR keyframe arrives -> 0 ms added wake latency!).
 *
 * 3. Idle grace elapsed (2 s after all apps close /dev/videoN):
 *    - wllink-d closes tx_fd and reaps wllink-cam -> 100% of FFmpeg RAM returns to OS immediately,
 *      while wllink-d keeps /dev/videoN alive in standby.
 */
struct VideoV4l {
    bool active;
    int ctl_fd;
    int v4l_fd;
    int dev_nr;
    bool dev_dynamic;
    int width;
    int height;
    bool consumer_active;

    /* On-demand wllink-cam child (only alive while streaming or within 2 s idle grace) */
    pid_t pid;
    int tx_fd;
};

static void find_cam_binary(char out[PATH_MAX]) {
    char self[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (n > 0) {
        self[n] = '\0';
        char *slash = strrchr(self, '/');
        if (slash) {
            *slash = '\0';
            snprintf(out, PATH_MAX, "%.4080s/wllink-cam", self);
            if (access(out, X_OK) == 0) return;
        }
    }
    const char *home = getenv("HOME");
    snprintf(out, PATH_MAX, "%s/.local/bin/wllink-cam", home ? home : "/usr");
}

static void write_one_dark_frame(int v4l_fd, int w, int h) {
    if (v4l_fd < 0 || w <= 0 || h <= 0) return;
    size_t sz = (size_t)w * (size_t)h * 2U;
    uint8_t *buf = malloc(sz);
    if (!buf) return;
    /* Void Rose #09090b in limited-range YUYV422: Y=16, U=128, V=128 */
    size_t pairs = ((size_t)w * (size_t)h) / 2U;
    for (size_t i = 0; i < pairs; i++) {
        buf[i * 4 + 0] = 0x10;
        buf[i * 4 + 1] = 0x80;
        buf[i * 4 + 2] = 0x10;
        buf[i * 4 + 3] = 0x80;
    }
    ssize_t wr = write(v4l_fd, buf, sz);
    (void)wr;
    free(buf);
}

static bool configure_v4l2_format(int v4l_fd, int w, int h) {
    if (v4l_fd < 0 || w <= 0 || h <= 0) return false;
    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    fmt.fmt.pix.width = (uint32_t)w;
    fmt.fmt.pix.height = (uint32_t)h;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    fmt.fmt.pix.bytesperline = (uint32_t)w * 2U;
    fmt.fmt.pix.sizeimage = (uint32_t)w * (uint32_t)h * 2U;
    fmt.fmt.pix.colorspace = V4L2_COLORSPACE_REC709;
    if (ioctl(v4l_fd, VIDIOC_S_FMT, &fmt) < 0) return false;

    struct v4l2_streamparm sp;
    memset(&sp, 0, sizeof(sp));
    sp.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    sp.parm.output.timeperframe.numerator = 1;
    sp.parm.output.timeperframe.denominator = 30;
    (void)ioctl(v4l_fd, VIDIOC_S_PARM, &sp);
    return true;
}

static void cleanup_stale_loopbacks(int ctl_fd) {
    DIR *d = opendir("/sys/devices/virtual/video4linux");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "video", 5) != 0) continue;
        char *end = NULL;
        unsigned long nr = strtoul(de->d_name + 5, &end, 10);
        if (!end || *end != '\0') continue;
        char npath[256];
        snprintf(npath, sizeof(npath), "/sys/devices/virtual/video4linux/%.64s/name", de->d_name);
        FILE *f = fopen(npath, "r");
        if (!f) continue;
        char label[128] = {0};
        if (fgets(label, sizeof(label), f)) {
            label[strcspn(label, "\r\n")] = '\0';
            if (strcmp(label, "Phone Camera") == 0) {
                (void)ioctl(ctl_fd, V4L2LOOPBACK_CTL_REMOVE, nr);
            }
        }
        fclose(f);
    }
    closedir(d);
}

VideoV4l *video_v4l_create(void) {
    VideoV4l *v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    v->ctl_fd = -1;
    v->v4l_fd = -1;
    v->dev_nr = -1;
    v->pid = -1;
    v->tx_fd = -1;
    return v;
}

void video_v4l_sleep_worker(VideoV4l *v) {
    if (!v) return;
    if (v->tx_fd >= 0) {
        close(v->tx_fd);
        v->tx_fd = -1;
    }
    if (v->pid > 0) {
        kill(v->pid, SIGTERM);
        waitpid(v->pid, NULL, 0);
        v->pid = -1;
    }
}

void video_v4l_on_child_exit(VideoV4l *v, pid_t pid) {
    if (!v || pid <= 0 || v->pid != pid) return;
    v->pid = -1;
    if (v->tx_fd >= 0) {
        close(v->tx_fd);
        v->tx_fd = -1;
    }
}

void video_v4l_stop(VideoV4l *v) {
    if (!v) return;
    video_v4l_sleep_worker(v);
    if (v->v4l_fd >= 0) {
        close(v->v4l_fd);
        v->v4l_fd = -1;
    }
    if (v->ctl_fd >= 0) {
        if (v->dev_dynamic && v->dev_nr >= 0) {
            ioctl(v->ctl_fd, V4L2LOOPBACK_CTL_REMOVE, (unsigned long)(uint32_t)v->dev_nr);
        }
        close(v->ctl_fd);
        v->ctl_fd = -1;
    }
    v->dev_nr = -1;
    v->dev_dynamic = false;
    v->width = 0;
    v->height = 0;
    v->active = false;
    v->consumer_active = false;
}

void video_v4l_destroy(VideoV4l *v) {
    if (!v) return;
    video_v4l_stop(v);
    free(v);
}

bool video_v4l_start(VideoV4l *v, int width, int height) {
    if (!v) return false;
    if (width <= 0) width = 1280;
    if (height <= 0) height = 720;

    /* Keep /dev/videoN alive across 720p <-> 1080p / Back <-> Front switches! */
    if (v->active) {
        v->width = width;
        v->height = height;
        if (!v->consumer_active && v->pid <= 0 && v->v4l_fd >= 0) {
            if (configure_v4l2_format(v->v4l_fd, width, height)) {
                write_one_dark_frame(v->v4l_fd, width, height);
            }
        }
        return true;
    }

    video_v4l_stop(v);

    v->ctl_fd = open("/dev/v4l2loopback", O_RDWR | O_CLOEXEC);
    if (v->ctl_fd < 0) return false;

    cleanup_stale_loopbacks(v->ctl_fd);

    struct v4l2_loopback_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.output_nr = -1;
    cfg.unused = -1;
    snprintf(cfg.card_label, sizeof(cfg.card_label), "Phone Camera");
    cfg.min_width = 320;
    cfg.max_width = 3840;
    cfg.min_height = 240;
    cfg.max_height = 2160;
    cfg.max_buffers = 2;
    cfg.max_openers = 8;
    cfg.announce_all_caps = 0; /* exclusive_caps=1 so OBS/Chrome treat it as a real capture webcam */

    int nr = ioctl(v->ctl_fd, V4L2LOOPBACK_CTL_ADD, &cfg);
    if (nr < 0) {
        close(v->ctl_fd);
        v->ctl_fd = -1;
        return false;
    }
    v->dev_nr = nr;
    v->dev_dynamic = true;

    char dev_path[64];
    snprintf(dev_path, sizeof(dev_path), "/dev/video%d", nr);
    for (int tries = 0; tries < 25; tries++) {
        v->v4l_fd = open(dev_path, O_RDWR | O_CLOEXEC);
        if (v->v4l_fd >= 0) break;
        usleep(10000);
    }
    if (v->v4l_fd < 0 || !configure_v4l2_format(v->v4l_fd, width, height)) {
        video_v4l_stop(v);
        return false;
    }

    /* Subscribe to v4l2loopback STREAMON/STREAMOFF usage events (POLLPRI in wllink-d!) */
    struct v4l2_event_subscription sub;
    memset(&sub, 0, sizeof(sub));
    sub.type = V4L2_EVENT_PRI_CLIENT_USAGE;
    sub.flags = V4L2_EVENT_SUB_FL_SEND_INITIAL;
    (void)ioctl(v->v4l_fd, VIDIOC_SUBSCRIBE_EVENT, &sub);

    /* Expose VIDEO_CAPTURE immediately while keeping 0 MiB FFmpeg standby RAM */
    write_one_dark_frame(v->v4l_fd, width, height);

    v->width = width;
    v->height = height;
    v->active = true;
    v->consumer_active = false;
    return true;
}

bool video_v4l_wake_worker(VideoV4l *v) {
    if (!v || !v->active || v->v4l_fd < 0) return false;

    /* If worker is already warm (e.g. consumer reopened during 2 s idle grace), send warmup ping */
    if (v->pid > 0 && v->tx_fd >= 0) {
        uint8_t ping[8] = { 0, 0, 0, 0, 0xFF, 0, 0, 0 };
        ssize_t w = write(v->tx_fd, ping, sizeof(ping));
        if (w == (ssize_t)sizeof(ping)) return true;
        video_v4l_sleep_worker(v);
    }

    /* Write 1 immediate dark frame at t=0 ms so OBS's 166 ms select() never fires during 48 ms spawn */
    write_one_dark_frame(v->v4l_fd, v->width, v->height);

    int in_p[2];
    if (pipe2(in_p, O_CLOEXEC) != 0) return false;
    fcntl(in_p[1], F_SETPIPE_SZ, 1048576);

    char bin[PATH_MAX], ws[16], hs[16];
    find_cam_binary(bin);
    snprintf(ws, sizeof(ws), "%d", v->width);
    snprintf(hs, sizeof(hs), "%d", v->height);

    pid_t pid = fork();
    if (pid < 0) {
        close(in_p[0]);
        close(in_p[1]);
        return false;
    }
    if (pid == 0) {
        /* Inherit pipe on STDIN (0) and shared kernel v4l2_fh writer handle on FD 3! */
        if (dup2(in_p[0], STDIN_FILENO) < 0) _exit(126);
        if (dup2(v->v4l_fd, 3) < 0) _exit(126);
        /* Ensure FD 3 stays open across exec (dup2 clears FD_CLOEXEC unless target == source) */
        int fl3 = fcntl(3, F_GETFD, 0);
        if (fl3 >= 0) fcntl(3, F_SETFD, fl3 & ~FD_CLOEXEC);
        if (in_p[0] != STDIN_FILENO && in_p[0] != 3) close(in_p[0]);
        if (in_p[1] != STDIN_FILENO && in_p[1] != 3) close(in_p[1]);
        execl(bin, "wllink-cam", "3", ws, hs, (char *)NULL);
        _exit(127);
    }

    close(in_p[0]);
    int fl = fcntl(in_p[1], F_GETFL, 0);
    if (fl >= 0) fcntl(in_p[1], F_SETFL, fl | O_NONBLOCK);

    v->pid = pid;
    v->tx_fd = in_p[1];
    return true;
}

bool video_v4l_active(const VideoV4l *v) { return v && v->active; }
int  video_v4l_dev_nr(const VideoV4l *v) { return (v && v->active) ? v->dev_nr : -1; }
int  video_v4l_event_fd(const VideoV4l *v) { return (v && v->active) ? v->v4l_fd : -1; }

int video_v4l_poll_usage(VideoV4l *v) {
    if (!v || !v->active || v->v4l_fd < 0) return -1;
    int latest = -1;
    for (;;) {
        struct v4l2_event ev;
        memset(&ev, 0, sizeof(ev));
        if (ioctl(v->v4l_fd, VIDIOC_DQEVENT, &ev) < 0) break;
        if (ev.type == V4L2_EVENT_PRI_CLIENT_USAGE) {
            const struct v4l2_event_client_usage *u =
                (const struct v4l2_event_client_usage *)&ev.u;
            latest = (u->count > 0U) ? 1 : 0;
        }
        if (ev.pending == 0) break;
    }
    if (latest >= 0) {
        v->consumer_active = (latest > 0);
    }
    return latest;
}

void video_v4l_push_h264(VideoV4l *v, const uint8_t *nalu, size_t len, uint8_t rot) {
    if (!v || !v->active || v->tx_fd < 0 || !nalu || len == 0 || len > WLLINK_MAX_VIDEO_FRAME) return;
    uint8_t hdr[8];
    wl_put_u32(hdr, (uint32_t)len);
    hdr[4] = rot & 3U;
    hdr[5] = hdr[6] = hdr[7] = 0;

    struct iovec iov[2] = {
        { .iov_base = hdr, .iov_len = 8 },
        { .iov_base = (void *)nalu, .iov_len = len },
    };
    ssize_t w = writev(v->tx_fd, iov, 2);
    if (w < 0) {
        if (errno == EPIPE) video_v4l_sleep_worker(v);
        return;
    }
    size_t total = 8 + len;
    if ((size_t)w < total) {
        int fl = fcntl(v->tx_fd, F_GETFL, 0);
        if (fl >= 0) fcntl(v->tx_fd, F_SETFL, fl & ~O_NONBLOCK);
        size_t done = (size_t)w;
        if (done < 8) {
            size_t rem = 8 - done;
            if (write(v->tx_fd, hdr + done, rem) != (ssize_t)rem) { video_v4l_sleep_worker(v); return; }
            done = 8;
        }
        size_t off = done - 8;
        while (off < len) {
            ssize_t r = write(v->tx_fd, nalu + off, len - off);
            if (r <= 0) { video_v4l_sleep_worker(v); return; }
            off += (size_t)r;
        }
        if (fl >= 0) fcntl(v->tx_fd, F_SETFL, fl);
    }
}
