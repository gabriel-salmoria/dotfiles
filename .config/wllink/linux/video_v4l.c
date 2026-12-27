#define _GNU_SOURCE
#include "video_v4l.h"
#include <linux/types.h>
#include "v4l2loopback.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
#include <linux/videodev2.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define VID_Q_SLOTS 4

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
    uint8_t rot;
} VidSlot;

struct VideoV4l {
    bool active;
    int ctl_fd;
    int v4l_fd;
    int dev_nr;
    bool dev_dynamic;
    int out_w;
    int out_h;
    bool wrote_first_frame;

    /* FFmpeg H.264 decoder (tries AMD VCN VA-API first, automatic SW fallback) */
    AVCodecContext *dec_ctx;
    AVBufferRef *hw_dev;
    AVFrame *frame;
    AVFrame *sw_frame;
    AVPacket *pkt;

    /* Intermediate YUV420P staging (when decoder outputs NV12/other) + rotated YUV420P buffer */
    struct SwsContext *to_yuv_sws;
    int to_yuv_w, to_yuv_h, to_yuv_fmt;
    uint8_t *yuv_buf;
    size_t yuv_cap;

    uint8_t *rot_buf;
    size_t rot_cap;

    /* Final YUV420P -> YUYV422 scaler (either full frame or aspect-fit when rotated mid-stream!) */
    struct SwsContext *sws;
    int sws_sw, sws_sh, sws_dw, sws_dh, sws_fmt;
    uint8_t *yuyv_buf;
    size_t yuyv_sz;
    uint8_t *fit_yuyv_buf;
    size_t fit_yuyv_sz;

    /* On-demand decode worker thread (only runs while camera is active!) */
    pthread_t thr;
    bool thr_running;
    bool quit;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    VidSlot q[VID_Q_SLOTS];
    int q_head;
    int q_count;
};

static enum AVPixelFormat get_hw_format(AVCodecContext *ctx, const enum AVPixelFormat *pix_fmts) {
    (void)ctx;
    for (const enum AVPixelFormat *p = pix_fmts; *p != AV_PIX_FMT_NONE; p++) {
        if (*p == AV_PIX_FMT_VAAPI) return *p;
    }
    return pix_fmts[0];
}

static bool init_decoder(VideoV4l *v) {
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) return false;

    v->dec_ctx = avcodec_alloc_context3(codec);
    if (!v->dec_ctx) return false;
    v->dec_ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
    v->dec_ctx->flags2 |= AV_CODEC_FLAG2_FAST;
    v->dec_ctx->thread_type = FF_THREAD_SLICE; /* zero frame-buffering latency (saves 33-66 ms!) */
    v->dec_ctx->thread_count = 2;

    av_log_set_level(AV_LOG_ERROR);
    if (access("/usr/lib/dri/radeonsi_drv_video.so", R_OK) == 0 ||
        access("/usr/lib/dri/iHD_drv_video.so", R_OK) == 0) {
        if (av_hwdevice_ctx_create(&v->hw_dev, AV_HWDEVICE_TYPE_VAAPI, "/dev/dri/renderD128", NULL, 0) == 0) {
            v->dec_ctx->hw_device_ctx = av_buffer_ref(v->hw_dev);
            v->dec_ctx->get_format = get_hw_format;
        }
    }

    if (avcodec_open2(v->dec_ctx, codec, NULL) < 0) {
        avcodec_free_context(&v->dec_ctx);
        if (v->hw_dev) { av_buffer_unref(&v->hw_dev); v->hw_dev = NULL; }
        v->dec_ctx = avcodec_alloc_context3(codec);
        if (!v->dec_ctx) return false;
        v->dec_ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
        v->dec_ctx->thread_type = FF_THREAD_SLICE;
        v->dec_ctx->thread_count = 2;
        if (avcodec_open2(v->dec_ctx, codec, NULL) < 0) {
            avcodec_free_context(&v->dec_ctx);
            return false;
        }
    }

    v->frame = av_frame_alloc();
    v->sw_frame = av_frame_alloc();
    v->pkt = av_packet_alloc();
    return v->frame && v->sw_frame && v->pkt;
}

static void fill_yuyv_dark(uint8_t *buf, int w, int h) {
    /* Void Rose #09090b in limited-range YUYV422: Y=16, U=128, V=128 */
    size_t pairs = ((size_t)w * (size_t)h) / 2U;
    for (size_t i = 0; i < pairs; i++) {
        buf[i * 4 + 0] = 0x10;
        buf[i * 4 + 1] = 0x80;
        buf[i * 4 + 2] = 0x10;
        buf[i * 4 + 3] = 0x80;
    }
}

static bool configure_v4l2_format(VideoV4l *v, int w, int h) {
    if (v->v4l_fd < 0 || w <= 0 || h <= 0) return false;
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
    if (ioctl(v->v4l_fd, VIDIOC_S_FMT, &fmt) < 0) return false;

    /* Set explicit 30 fps stream parm so OBS/Chrome/Discord report valid framerate instead of 0/1 */
    struct v4l2_streamparm sp;
    memset(&sp, 0, sizeof(sp));
    sp.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    sp.parm.output.timeperframe.numerator = 1;
    sp.parm.output.timeperframe.denominator = 30;
    (void)ioctl(v->v4l_fd, VIDIOC_S_PARM, &sp);

    v->out_w = w;
    v->out_h = h;
    size_t need = (size_t)w * (size_t)h * 2U;
    if (need > v->yuyv_sz) {
        uint8_t *nb = realloc(v->yuyv_buf, need);
        if (!nb) return false;
        v->yuyv_buf = nb;
        v->yuyv_sz = need;
    }
    return true;
}

/* Remove any leftover/zombie "Phone Camera" loopback devices before creating a clean one */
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
                /* Fails cleanly with EBUSY if another active opener holds it; succeeds on zombies! */
                (void)ioctl(ctl_fd, V4L2LOOPBACK_CTL_REMOVE, nr);
            }
        }
        fclose(f);
    }
    closedir(d);
}

static bool open_loopback_device(VideoV4l *v, int w, int h) {
    v->ctl_fd = open("/dev/v4l2loopback", O_RDWR | O_CLOEXEC);
    if (v->ctl_fd < 0) return false;

    cleanup_stale_loopbacks(v->ctl_fd);

    struct v4l2_loopback_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.output_nr = -1; /* auto-allocate next free /dev/videoN */
    cfg.unused = -1;
    snprintf(cfg.card_label, sizeof(cfg.card_label), "Phone Camera");
    cfg.min_width = 320;
    cfg.max_width = 3840;
    cfg.min_height = 240;
    cfg.max_height = 2160;
    cfg.max_buffers = 4;
    cfg.max_openers = 8;
    cfg.announce_all_caps = 0; /* exclusive_caps=1 so Chrome/OBS treat it as a real capture webcam */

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
    /* udev needs a few milliseconds to apply video group/uaccess ACL to the newly added node */
    for (int tries = 0; tries < 25; tries++) {
        v->v4l_fd = open(dev_path, O_RDWR | O_CLOEXEC);
        if (v->v4l_fd >= 0) break;
        usleep(10000);
    }
    if (v->v4l_fd < 0) {
        ioctl(v->ctl_fd, V4L2LOOPBACK_CTL_REMOVE, (unsigned long)(uint32_t)v->dev_nr);
        close(v->ctl_fd);
        v->ctl_fd = -1;
        v->dev_nr = -1;
        v->dev_dynamic = false;
        return false;
    }
    if (!configure_v4l2_format(v, w, h)) {
        close(v->v4l_fd);
        v->v4l_fd = -1;
        ioctl(v->ctl_fd, V4L2LOOPBACK_CTL_REMOVE, (unsigned long)(uint32_t)v->dev_nr);
        close(v->ctl_fd);
        v->ctl_fd = -1;
        v->dev_nr = -1;
        v->dev_dynamic = false;
        return false;
    }
    v->wrote_first_frame = false;
    return true;
}

/* Fast planar rotation (rot: 1=90° CW, 2=180°, 3=270° CW) */
static void rotate_plane(const uint8_t *src, int src_stride, int sw, int sh,
                         uint8_t *dst, int dst_stride, uint8_t rot) {
    if (rot == 1) {
        /* 90° CW: dst(dx = sh-1-y, dy = x), dst size = sh x sw */
        for (int y = 0; y < sh; y++) {
            const uint8_t *row = src + (size_t)y * (size_t)src_stride;
            int dx = sh - 1 - y;
            for (int x = 0; x < sw; x++) {
                dst[(size_t)x * (size_t)dst_stride + (size_t)dx] = row[x];
            }
        }
    } else if (rot == 2) {
        /* 180°: dst(dx = sw-1-x, dy = sh-1-y) */
        for (int y = 0; y < sh; y++) {
            const uint8_t *row = src + (size_t)y * (size_t)src_stride;
            uint8_t *drow = dst + (size_t)(sh - 1 - y) * (size_t)dst_stride;
            for (int x = 0; x < sw; x++) {
                drow[sw - 1 - x] = row[x];
            }
        }
    } else if (rot == 3) {
        /* 270° CW (90° CCW): dst(dx = y, dy = sw-1-x), dst size = sh x sw */
        for (int y = 0; y < sh; y++) {
            const uint8_t *row = src + (size_t)y * (size_t)src_stride;
            for (int x = 0; x < sw; x++) {
                dst[(size_t)(sw - 1 - x) * (size_t)dst_stride + (size_t)y] = row[x];
            }
        }
    }
}

static bool ensure_buf(uint8_t **ptr, size_t *cap, size_t need) {
    if (need <= *cap) return true;
    uint8_t *nb = realloc(*ptr, need);
    if (!nb) return false;
    *ptr = nb;
    *cap = need;
    return true;
}

static void decode_and_emit(VideoV4l *v, const uint8_t *nalu, size_t len, uint8_t rot) {
    if (!v->dec_ctx || v->v4l_fd < 0 || !nalu || len == 0) return;

    v->pkt->data = (uint8_t *)nalu;
    v->pkt->size = (int)len;
    if (avcodec_send_packet(v->dec_ctx, v->pkt) < 0) return;

    while (avcodec_receive_frame(v->dec_ctx, v->frame) == 0) {
        AVFrame *src = v->frame;
        if (src->format == AV_PIX_FMT_VAAPI) {
            av_frame_unref(v->sw_frame);
            if (av_hwframe_transfer_data(v->sw_frame, src, 0) < 0) continue;
            src = v->sw_frame;
        }
        int fw = src->width, fh = src->height;
        if (fw <= 0 || fh <= 0) continue;
        rot &= 3U;

        const uint8_t *in_planes[4] = { src->data[0], src->data[1], src->data[2], NULL };
        int in_lines[4] = { src->linesize[0], src->linesize[1], src->linesize[2], 0 };
        int in_w = fw, in_h = fh;
        enum AVPixelFormat in_fmt = (enum AVPixelFormat)src->format;

        /* Apply physical phone rotation so image is always upright in OBS, browsers, and wlcam! */
        if (rot != 0) {
            const uint8_t *y_p = src->data[0], *u_p = src->data[1], *v_p = src->data[2];
            int y_s = src->linesize[0], u_s = src->linesize[1], v_s = src->linesize[2];

            if (in_fmt != AV_PIX_FMT_YUV420P && in_fmt != AV_PIX_FMT_YUVJ420P) {
                size_t ysz = (size_t)fw * (size_t)fh;
                size_t uvsz = (size_t)(fw / 2) * (size_t)(fh / 2);
                if (!ensure_buf(&v->yuv_buf, &v->yuv_cap, ysz + uvsz * 2U)) continue;
                if (!v->to_yuv_sws || v->to_yuv_w != fw || v->to_yuv_h != fh || v->to_yuv_fmt != src->format) {
                    if (v->to_yuv_sws) sws_freeContext(v->to_yuv_sws);
                    v->to_yuv_sws = sws_getContext(fw, fh, in_fmt, fw, fh, AV_PIX_FMT_YUV420P,
                                                   SWS_FAST_BILINEAR, NULL, NULL, NULL);
                    v->to_yuv_w = fw; v->to_yuv_h = fh; v->to_yuv_fmt = src->format;
                }
                if (!v->to_yuv_sws) continue;
                uint8_t *dp[3] = { v->yuv_buf, v->yuv_buf + ysz, v->yuv_buf + ysz + uvsz };
                int dl[3] = { fw, fw / 2, fw / 2 };
                sws_scale(v->to_yuv_sws, (const uint8_t *const *)src->data, src->linesize, 0, fh, dp, dl);
                y_p = dp[0]; u_p = dp[1]; v_p = dp[2];
                y_s = dl[0]; u_s = dl[1]; v_s = dl[2];
                in_fmt = AV_PIX_FMT_YUV420P;
            }

            int rw = (rot == 1 || rot == 3) ? fh : fw;
            int rh = (rot == 1 || rot == 3) ? fw : fh;
            size_t rysz = (size_t)rw * (size_t)rh;
            size_t ruvsz = (size_t)(rw / 2) * (size_t)(rh / 2);
            if (!ensure_buf(&v->rot_buf, &v->rot_cap, rysz + ruvsz * 2U)) continue;

            uint8_t *ry = v->rot_buf;
            uint8_t *ru = ry + rysz;
            uint8_t *rv = ru + ruvsz;
            rotate_plane(y_p, y_s, fw, fh, ry, rw, rot);
            rotate_plane(u_p, u_s, fw / 2, fh / 2, ru, rw / 2, rot);
            rotate_plane(v_p, v_s, fw / 2, fh / 2, rv, rw / 2, rot);

            in_planes[0] = ry; in_planes[1] = ru; in_planes[2] = rv;
            in_lines[0] = rw;  in_lines[1] = rw / 2; in_lines[2] = rw / 2;
            in_w = rw;
            in_h = rh;
        }

        /* Try native dimensions first (succeeds on frame 1 or whenever no reader holds device);
         * if a reader (OBS/wlcam) already locked V4L2 geometry (EBUSY on mid-stream 90° turn),
         * smoothly aspect-fit into the active out_w x out_h YUYV canvas so stream NEVER breaks! */
        if (in_w != v->out_w || in_h != v->out_h) {
            (void)configure_v4l2_format(v, in_w, in_h);
        }

        if (in_w == v->out_w && in_h == v->out_h) {
            if (!v->sws || v->sws_sw != in_w || v->sws_sh != in_h ||
                v->sws_dw != v->out_w || v->sws_dh != v->out_h || v->sws_fmt != (int)in_fmt) {
                if (v->sws) sws_freeContext(v->sws);
                v->sws = sws_getContext(in_w, in_h, in_fmt,
                                        v->out_w, v->out_h, AV_PIX_FMT_YUYV422,
                                        SWS_FAST_BILINEAR, NULL, NULL, NULL);
                v->sws_sw = in_w; v->sws_sh = in_h;
                v->sws_dw = v->out_w; v->sws_dh = v->out_h;
                v->sws_fmt = (int)in_fmt;
            }
            if (!v->sws || !v->yuyv_buf) continue;
            uint8_t *dst_planes[1] = { v->yuyv_buf };
            int dst_lines[1] = { v->out_w * 2 };
            sws_scale(v->sws, in_planes, in_lines, 0, in_h, dst_planes, dst_lines);
        } else {
            /* Aspect-preserving center fit onto #09090b YUYV canvas (even width/offset for YUYV macropixels) */
            double sx = (double)v->out_w / (double)in_w;
            double sy = (double)v->out_h / (double)in_h;
            double sc = (sx < sy) ? sx : sy;
            int dw = ((int)(in_w * sc)) & ~1;
            int dh = ((int)(in_h * sc)) & ~1;
            if (dw < 2) dw = 2;
            if (dh < 2) dh = 2;
            if (dw > v->out_w) dw = v->out_w & ~1;
            if (dh > v->out_h) dh = v->out_h & ~1;
            int ox = ((v->out_w - dw) / 2) & ~1;
            int oy = (v->out_h - dh) / 2;

            size_t fneed = (size_t)dw * (size_t)dh * 2U;
            if (!ensure_buf(&v->fit_yuyv_buf, &v->fit_yuyv_sz, fneed)) continue;
            if (!v->sws || v->sws_sw != in_w || v->sws_sh != in_h ||
                v->sws_dw != dw || v->sws_dh != dh || v->sws_fmt != (int)in_fmt) {
                if (v->sws) sws_freeContext(v->sws);
                v->sws = sws_getContext(in_w, in_h, in_fmt,
                                        dw, dh, AV_PIX_FMT_YUYV422,
                                        SWS_FAST_BILINEAR, NULL, NULL, NULL);
                v->sws_sw = in_w; v->sws_sh = in_h;
                v->sws_dw = dw;   v->sws_dh = dh;
                v->sws_fmt = (int)in_fmt;
            }
            if (!v->sws || !v->yuyv_buf) continue;
            uint8_t *fp[1] = { v->fit_yuyv_buf };
            int fl[1] = { dw * 2 };
            sws_scale(v->sws, in_planes, in_lines, 0, in_h, fp, fl);

            fill_yuyv_dark(v->yuyv_buf, v->out_w, v->out_h);
            for (int row = 0; row < dh; row++) {
                memcpy(v->yuyv_buf + ((size_t)(oy + row) * (size_t)v->out_w + (size_t)ox) * 2U,
                       v->fit_yuyv_buf + (size_t)row * (size_t)dw * 2U,
                       (size_t)dw * 2U);
            }
        }

        ssize_t wr = write(v->v4l_fd, v->yuyv_buf, (size_t)v->out_w * (size_t)v->out_h * 2U);
        if (wr > 0) v->wrote_first_frame = true;
    }
}

static void *video_worker_main(void *arg) {
    VideoV4l *v = arg;
    uint8_t *local = NULL;
    size_t local_cap = 0;

    for (;;) {
        size_t len = 0;
        uint8_t rot = 0;
        pthread_mutex_lock(&v->mu);
        while (!v->quit && v->q_count == 0) {
            if (!v->wrote_first_frame) {
                /* Wait up to 300 ms for the real frame 1 (carrying phone orientation!) before
                 * writing a fallback dark frame so exclusive_caps=1 always exposes VIDEO_CAPTURE */
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_nsec += 300000000L;
                if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
                int rc = pthread_cond_timedwait(&v->cv, &v->mu, &ts);
                if (rc == ETIMEDOUT && !v->quit && v->q_count == 0 && !v->wrote_first_frame) {
                    pthread_mutex_unlock(&v->mu);
                    if (v->v4l_fd >= 0 && v->yuyv_buf && v->out_w > 0 && v->out_h > 0) {
                        fill_yuyv_dark(v->yuyv_buf, v->out_w, v->out_h);
                        ssize_t wr = write(v->v4l_fd, v->yuyv_buf,
                                           (size_t)v->out_w * (size_t)v->out_h * 2U);
                        if (wr > 0) v->wrote_first_frame = true;
                    }
                    pthread_mutex_lock(&v->mu);
                }
            } else {
                pthread_cond_wait(&v->cv, &v->mu);
            }
        }
        if (v->quit) {
            pthread_mutex_unlock(&v->mu);
            break;
        }
        VidSlot *sl = &v->q[v->q_head];
        len = sl->len;
        rot = sl->rot;
        if (len > local_cap) {
            uint8_t *nb = realloc(local, len);
            if (nb) { local = nb; local_cap = len; }
            else len = 0;
        }
        if (len > 0) memcpy(local, sl->data, len);
        v->q_head = (v->q_head + 1) % VID_Q_SLOTS;
        v->q_count--;
        pthread_mutex_unlock(&v->mu);

        if (len > 0) decode_and_emit(v, local, len, rot);
    }
    free(local);
    return NULL;
}

VideoV4l *video_v4l_create(void) {
    VideoV4l *v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    v->ctl_fd = -1;
    v->v4l_fd = -1;
    v->dev_nr = -1;
    pthread_mutex_init(&v->mu, NULL);
    pthread_cond_init(&v->cv, NULL);
    return v;
}

void video_v4l_destroy(VideoV4l *v) {
    if (!v) return;
    video_v4l_stop(v);
    for (int i = 0; i < VID_Q_SLOTS; i++) free(v->q[i].data);
    pthread_mutex_destroy(&v->mu);
    pthread_cond_destroy(&v->cv);
    free(v);
}

bool video_v4l_start(VideoV4l *v, int width, int height) {
    if (!v) return false;
    video_v4l_stop(v);
    if (width <= 0) width = 1280;
    if (height <= 0) height = 720;

    if (!open_loopback_device(v, width, height)) return false;
    if (!init_decoder(v)) {
        video_v4l_stop(v);
        return false;
    }

    pthread_mutex_lock(&v->mu);
    v->quit = false;
    v->q_head = 0;
    v->q_count = 0;
    pthread_mutex_unlock(&v->mu);

    if (pthread_create(&v->thr, NULL, video_worker_main, v) != 0) {
        video_v4l_stop(v);
        return false;
    }
    v->thr_running = true;
    v->active = true;
    return true;
}

void video_v4l_stop(VideoV4l *v) {
    if (!v) return;
    if (v->thr_running) {
        pthread_mutex_lock(&v->mu);
        v->quit = true;
        pthread_cond_broadcast(&v->cv);
        pthread_mutex_unlock(&v->mu);
        pthread_join(v->thr, NULL);
        v->thr_running = false;
    }
    v->active = false;
    if (v->to_yuv_sws) { sws_freeContext(v->to_yuv_sws); v->to_yuv_sws = NULL; }
    if (v->sws) { sws_freeContext(v->sws); v->sws = NULL; }
    if (v->frame) { av_frame_free(&v->frame); }
    if (v->sw_frame) { av_frame_free(&v->sw_frame); }
    if (v->pkt) { av_packet_free(&v->pkt); }
    if (v->dec_ctx) { avcodec_free_context(&v->dec_ctx); }
    if (v->hw_dev) { av_buffer_unref(&v->hw_dev); }
    free(v->yuv_buf);      v->yuv_buf = NULL;      v->yuv_cap = 0;
    free(v->rot_buf);      v->rot_buf = NULL;      v->rot_cap = 0;
    free(v->yuyv_buf);     v->yuyv_buf = NULL;     v->yuyv_sz = 0;
    free(v->fit_yuyv_buf); v->fit_yuyv_buf = NULL; v->fit_yuyv_sz = 0;
    if (v->v4l_fd >= 0) { close(v->v4l_fd); v->v4l_fd = -1; }
    if (v->ctl_fd >= 0) {
        if (v->dev_dynamic && v->dev_nr >= 0) {
            ioctl(v->ctl_fd, V4L2LOOPBACK_CTL_REMOVE, (unsigned long)(uint32_t)v->dev_nr);
        }
        close(v->ctl_fd);
        v->ctl_fd = -1;
    }
    v->dev_nr = -1;
    v->dev_dynamic = false;
}

bool video_v4l_active(const VideoV4l *v) { return v && v->active; }
int  video_v4l_dev_nr(const VideoV4l *v) { return v ? v->dev_nr : -1; }

void video_v4l_push_h264(VideoV4l *v, const uint8_t *nalu, size_t len, uint8_t rot) {
    if (!v || !v->active || !nalu || len == 0 || len > WLLINK_MAX_VIDEO_FRAME) return;
    pthread_mutex_lock(&v->mu);
    /* Drop oldest unconsumed frame if decoder ever lags to keep glass-to-glass latency flat! */
    int tail;
    if (v->q_count == VID_Q_SLOTS) {
        tail = v->q_head;
        v->q_head = (v->q_head + 1) % VID_Q_SLOTS;
    } else {
        tail = (v->q_head + v->q_count) % VID_Q_SLOTS;
        v->q_count++;
    }
    VidSlot *sl = &v->q[tail];
    if (len > sl->cap) {
        uint8_t *nb = realloc(sl->data, len);
        if (!nb) { pthread_mutex_unlock(&v->mu); return; }
        sl->data = nb;
        sl->cap = len;
    }
    memcpy(sl->data, nalu, len);
    sl->len = len;
    sl->rot = rot & 3U;
    pthread_cond_signal(&v->cv);
    pthread_mutex_unlock(&v->mu);
}
