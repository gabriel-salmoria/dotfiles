#define _GNU_SOURCE
#include "video_v4l.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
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

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    int v4l_fd = atoi(argv[1]);
    int w = atoi(argv[2]);
    int h = atoi(argv[3]);
    if (v4l_fd < 3 || w < 320 || h < 240 || w > 3840 || h > 2160) return 2;

    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sig;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    VideoV4l *v = video_v4l_create();
    if (!v) return 1;
    if (!video_v4l_attach_fd(v, v4l_fd, w, h)) {
        video_v4l_destroy(v);
        return 1;
    }

    int fl = fcntl(STDIN_FILENO, F_GETFL, 0);
    if (fl >= 0) fcntl(STDIN_FILENO, F_SETFL, fl | O_NONBLOCK);

    uint8_t hdr[8];
    size_t hdr_got = 0;
    uint32_t frame_len = 0;
    uint8_t frame_rot = 0;
    size_t body_got = 0;
    uint8_t *buf = NULL;
    size_t cap = 0;
    bool eof = false;

    while (!g_stop && !eof) {
        struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN };
        int pr = poll(&pfd, 1, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (pfd.revents & (POLLIN | POLLHUP | POLLERR)) {
            for (;;) {
                if (hdr_got < 8) {
                    ssize_t n = read(STDIN_FILENO, hdr + hdr_got, 8 - hdr_got);
                    if (n < 0) {
                        if (errno == EINTR) continue;
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        eof = true;
                        break;
                    }
                    if (n == 0) { eof = true; break; }
                    hdr_got += (size_t)n;
                    if (hdr_got < 8) continue;
                    frame_len = wl_get_u32(hdr);
                    frame_rot = hdr[4];
                    body_got = 0;
                    /* 0-length control ping (hdr[4] == 0xFF): re-arm warmup keepalive + flush decoder */
                    if (frame_len == 0) {
                        if (frame_rot == 0xFF) video_v4l_wake_worker(v);
                        hdr_got = 0;
                        continue;
                    }
                    if (frame_len > WLLINK_MAX_VIDEO_FRAME) {
                        eof = true;
                        break;
                    }
                    if (frame_len > cap) {
                        uint8_t *nb = realloc(buf, frame_len);
                        if (!nb) { eof = true; break; }
                        buf = nb;
                        cap = frame_len;
                    }
                }
                ssize_t n = read(STDIN_FILENO, buf + body_got, frame_len - body_got);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    eof = true;
                    break;
                }
                if (n == 0) { eof = true; break; }
                body_got += (size_t)n;
                if (body_got == frame_len) {
                    video_v4l_push_h264(v, buf, frame_len, frame_rot & 3U);
                    hdr_got = 0;
                    body_got = 0;
                }
            }
        }
    }

    free(buf);
    video_v4l_destroy(v);
    return 0;
}
