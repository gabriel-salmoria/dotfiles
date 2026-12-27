#define _GNU_SOURCE
#include "video_v4l.h"

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

static bool read_full(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t off = 0;
    while (off < len && !g_stop) {
        ssize_t n = read(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        off += (size_t)n;
    }
    return off == len;
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    int w = atoi(argv[1]);
    int h = atoi(argv[2]);
    if (w < 320 || h < 240 || w > 3840 || h > 2160) return 2;

    signal(SIGPIPE, SIG_IGN);
    /* IMPORTANT: sigaction WITHOUT SA_RESTART so SIGTERM interrupts blocking read() cleanly
     * and runs video_v4l_destroy() -> V4L2LOOPBACK_CTL_REMOVE (zero zombie /dev/videoN!) */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sig;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    VideoV4l *v = video_v4l_create();
    if (!v) {
        dprintf(STDOUT_FILENO, "ERR alloc\n");
        return 1;
    }
    if (!video_v4l_start(v, w, h)) {
        video_v4l_destroy(v);
        dprintf(STDOUT_FILENO, "ERR v4l2loopback\n");
        return 1;
    }
    dprintf(STDOUT_FILENO, "OK %d\n", video_v4l_dev_nr(v));

    uint8_t *buf = NULL;
    size_t cap = 0;
    while (!g_stop) {
        uint8_t hdr[8];
        if (!read_full(STDIN_FILENO, hdr, 8)) break;
        uint32_t len = wl_get_u32(hdr);
        uint8_t rot = hdr[4] & 3U;
        if (len == 0 || len > WLLINK_MAX_VIDEO_FRAME) break;
        if (len > cap) {
            uint8_t *nb = realloc(buf, len);
            if (!nb) break;
            buf = nb;
            cap = len;
        }
        if (!read_full(STDIN_FILENO, buf, len)) break;
        video_v4l_push_h264(v, buf, len, rot);
    }

    free(buf);
    video_v4l_destroy(v);
    return 0;
}
