#define _GNU_SOURCE
#include "video_v4l.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

/*
 * Zero-idle-overhead proxy for wllink-cam:
 * Keeps wllink-d free of libavcodec/libswscale/Mesa/90 codec .so mappings (~1.8 MiB idle PSS).
 * Spawns wllink-cam ONLY while Phone Camera is active, and reaps 100% of VA-API/FFmpeg RAM on stop.
 */
struct VideoV4l {
    pid_t pid;
    int tx_fd;
    int dev_nr;
    int width;
    int height;
    bool active;
};

static void find_cam_binary(char out[PATH_MAX]) {
    /* Prefer sibling binary next to wllink-d, fallback to ~/.local/bin/wllink-cam */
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

VideoV4l *video_v4l_create(void) {
    VideoV4l *v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    v->pid = -1;
    v->tx_fd = -1;
    v->dev_nr = -1;
    return v;
}

void video_v4l_stop(VideoV4l *v) {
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
    v->dev_nr = -1;
    v->width = 0;
    v->height = 0;
    v->active = false;
}

void video_v4l_destroy(VideoV4l *v) {
    if (!v) return;
    video_v4l_stop(v);
    free(v);
}

bool video_v4l_start(VideoV4l *v, int width, int height) {
    if (!v) return false;
    /* Keep the active /dev/videoN worker alive across 720p <-> 1080p / Back <-> Front switches!
     * video_v4l.c dynamically handles resolution & orientation changes in-place without
     * tearing down /dev/videoN (so OBS and wlcam never freeze on a dead node). */
    if (v->active) {
        v->width = width;
        v->height = height;
        return true;
    }
    video_v4l_stop(v);

    int in_p[2], out_p[2];
    if (pipe2(in_p, O_CLOEXEC) != 0) return false;
    if (pipe2(out_p, O_CLOEXEC) != 0) { close(in_p[0]); close(in_p[1]); return false; }

    /* Larger pipe buffer (1 MiB) so keyframe bursts never drop */
    fcntl(in_p[1], F_SETPIPE_SZ, 1048576);

    char bin[PATH_MAX], ws[16], hs[16];
    find_cam_binary(bin);
    snprintf(ws, sizeof(ws), "%d", width);
    snprintf(hs, sizeof(hs), "%d", height);

    pid_t pid = fork();
    if (pid < 0) {
        close(in_p[0]); close(in_p[1]);
        close(out_p[0]); close(out_p[1]);
        return false;
    }
    if (pid == 0) {
        dup2(in_p[0], STDIN_FILENO);
        dup2(out_p[1], STDOUT_FILENO);
        close(in_p[0]); close(in_p[1]);
        close(out_p[0]); close(out_p[1]);
        execl(bin, "wllink-cam", ws, hs, (char *)NULL);
        _exit(127);
    }

    close(in_p[0]);
    close(out_p[1]);

    char line[64] = {0};
    size_t got = 0;
    while (got + 1 < sizeof(line)) {
        ssize_t r = read(out_p[0], line + got, 1);
        if (r <= 0) break;
        if (line[got] == '\n') { line[got] = '\0'; break; }
        got++;
    }
    close(out_p[0]);

    int dev_nr = -1;
    if (sscanf(line, "OK %d", &dev_nr) != 1 || dev_nr < 0) {
        close(in_p[1]);
        waitpid(pid, NULL, 0);
        return false;
    }

    /* Non-blocking writes from daemon main loop so decoder backpressure never stalls input/audio */
    int fl = fcntl(in_p[1], F_GETFL, 0);
    if (fl >= 0) fcntl(in_p[1], F_SETFL, fl | O_NONBLOCK);

    v->pid = pid;
    v->tx_fd = in_p[1];
    v->dev_nr = dev_nr;
    v->width = width;
    v->height = height;
    v->active = true;
    return true;
}

bool video_v4l_active(const VideoV4l *v) {
    return v && v->active;
}

int video_v4l_dev_nr(const VideoV4l *v) {
    return (v && v->active) ? v->dev_nr : -1;
}

void video_v4l_push_h264(VideoV4l *v, const uint8_t *nalu, size_t len, uint8_t rot) {
    if (!v || !v->active || v->tx_fd < 0 || !nalu || len == 0 || len > WLLINK_MAX_VIDEO_FRAME) return;
    uint8_t hdr[8];
    wl_put_u32(hdr, (uint32_t)len);
    hdr[4] = rot & 3U;
    hdr[5] = hdr[6] = hdr[7] = 0;

    /* Write length+rot header + frame atomically if pipe has room, else finish cleanly */
    struct iovec iov[2] = {
        { .iov_base = hdr, .iov_len = 8 },
        { .iov_base = (void *)nalu, .iov_len = len },
    };
    ssize_t w = writev(v->tx_fd, iov, 2);
    if (w < 0) {
        if (errno == EPIPE) video_v4l_stop(v);
        return;
    }
    /* If partial write occurred (rare), finish synchronously to preserve framing */
    size_t total = 8 + len;
    if ((size_t)w < total) {
        int fl = fcntl(v->tx_fd, F_GETFL, 0);
        if (fl >= 0) fcntl(v->tx_fd, F_SETFL, fl & ~O_NONBLOCK);
        size_t done = (size_t)w;
        if (done < 8) {
            size_t rem = 8 - done;
            if (write(v->tx_fd, hdr + done, rem) != (ssize_t)rem) { video_v4l_stop(v); return; }
            done = 8;
        }
        size_t off = done - 8;
        while (off < len) {
            ssize_t r = write(v->tx_fd, nalu + off, len - off);
            if (r <= 0) { video_v4l_stop(v); return; }
            off += (size_t)r;
        }
        if (fl >= 0) fcntl(v->tx_fd, F_SETFL, fl);
    }
}
