/*
 * wlfm-thumbd — Crash-isolated lazy FFmpeg video thumbnail subprocess.
 * Spawned on demand by wlfm ONLY when a directory contains video files.
 * Dies automatically via PR_SET_PDEATHSIG when wlfm exits (0 MB idle).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <unistd.h>

static bool read_all(int fd, void *buf, size_t n) {
    unsigned char *p = buf;
    while (n > 0) {
        ssize_t r = read(fd, p, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        p += r;
        n -= (size_t)r;
    }
    return true;
}

static bool write_all(int fd, const void *buf, size_t n) {
    const unsigned char *p = buf;
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return false;
        p += w;
        n -= (size_t)w;
    }
    return true;
}

static unsigned char *decode_video_frame(const char *path, int target_px, uint32_t *w_out, uint32_t *h_out) {
    AVFormatContext *fmt = NULL;
    if (avformat_open_input(&fmt, path, NULL, NULL) < 0) return NULL;
    if (avformat_find_stream_info(fmt, NULL) < 0) {
        avformat_close_input(&fmt);
        return NULL;
    }

    int vidx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (vidx < 0) {
        avformat_close_input(&fmt);
        return NULL;
    }

    AVStream *st = fmt->streams[vidx];
    const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) {
        avformat_close_input(&fmt);
        return NULL;
    }

    AVCodecContext *cctx = avcodec_alloc_context3(codec);
    if (!cctx || avcodec_parameters_to_context(cctx, st->codecpar) < 0 ||
        avcodec_open2(cctx, codec, NULL) < 0) {
        avcodec_free_context(&cctx);
        avformat_close_input(&fmt);
        return NULL;
    }

    /* Seek to ~10% into the video for a representative frame (skipping black intros) */
    if (fmt->duration > AV_TIME_BASE * 5) {
        int64_t seek_ts = av_rescale_q(fmt->duration / 10, AV_TIME_BASE_Q, st->time_base);
        av_seek_frame(fmt, vidx, seek_ts, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(cctx);
    }

    AVPacket *pkt = av_packet_alloc();
    AVFrame *frm = av_frame_alloc();
    bool got = false;
    int tries = 0;
    while (av_read_frame(fmt, pkt) >= 0 && tries < 180) {
        if (pkt->stream_index == vidx) {
            tries++;
            if (avcodec_send_packet(cctx, pkt) == 0) {
                if (avcodec_receive_frame(cctx, frm) == 0) {
                    got = true;
                    av_packet_unref(pkt);
                    break;
                }
            }
        }
        av_packet_unref(pkt);
    }

    unsigned char *out = NULL;
    if (got && frm->width > 0 && frm->height > 0) {
        int sw = frm->width, sh = frm->height;
        int dw = sw, dh = sh;
        if (sw > target_px || sh > target_px) {
            if (sw >= sh) { dw = target_px; dh = (int)((double)sh * target_px / sw + 0.5); }
            else          { dh = target_px; dw = (int)((double)sw * target_px / sh + 0.5); }
            if (dw < 1) dw = 1;
            if (dh < 1) dh = 1;
        }
        struct SwsContext *sws = sws_getContext(sw, sh, (enum AVPixelFormat)frm->format,
                                                dw, dh, AV_PIX_FMT_BGRA, SWS_BILINEAR,
                                                NULL, NULL, NULL);
        if (sws) {
            size_t sz = (size_t)dw * (size_t)dh * 4;
            out = malloc(sz);
            if (out) {
                uint8_t *dst_data[4] = { out, NULL, NULL, NULL };
                int dst_linesize[4] = { dw * 4, 0, 0, 0 };
                sws_scale(sws, (const uint8_t *const *)frm->data, frm->linesize,
                          0, sh, dst_data, dst_linesize);
                *w_out = (uint32_t)dw;
                *h_out = (uint32_t)dh;
            }
            sws_freeContext(sws);
        }
    }

    av_frame_free(&frm);
    av_packet_free(&pkt);
    avcodec_free_context(&cctx);
    avformat_close_input(&fmt);
    return out;
}

int main(void) {
    prctl(PR_SET_PDEATHSIG, SIGTERM);
    av_log_set_level(AV_LOG_QUIET);

    for (;;) {
        uint32_t hdr[2];
        if (!read_all(STDIN_FILENO, hdr, sizeof(hdr))) break;
        uint32_t target_px = hdr[0];
        uint32_t path_len = hdr[1];
        if (path_len == 0 || path_len >= PATH_MAX || target_px == 0 || target_px > 512) break;

        char path[PATH_MAX];
        if (!read_all(STDIN_FILENO, path, path_len)) break;
        path[path_len] = '\0';

        uint32_t w = 0, h = 0;
        unsigned char *bgra = decode_video_frame(path, (int)target_px, &w, &h);
        uint32_t rep[2] = { bgra ? w : 0, bgra ? h : 0 };
        if (!write_all(STDOUT_FILENO, rep, sizeof(rep))) {
            free(bgra);
            break;
        }
        if (bgra) {
            bool ok = write_all(STDOUT_FILENO, bgra, (size_t)w * (size_t)h * 4);
            free(bgra);
            if (!ok) break;
        }
    }
    return 0;
}
