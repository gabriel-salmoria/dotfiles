#define _GNU_SOURCE
#include "thumbs.h"
#include <dirent.h>
#include <errno.h>
#include <librsvg/rsvg.h>
#include <limits.h>
#include <png.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <turbojpeg.h>
#include <unistd.h>
#include <webp/decode.h>

#define THUMB_MAGIC     0x574C4654u /* WLFT */
#define THUMB_CACHE_MAX 256
#define THUMB_QUEUE_MAX 512
#define THUMB_WORKERS   4

typedef struct {
    uint64_t key;
    int w, h;
    cairo_surface_t *surf;
    bool failed;
} CacheSlot;

typedef struct {
    uint64_t key;
    char path[PATH_MAX];
    char mime[64];
    int target_px;
    int priority;
    uint32_t gen;
} ThumbReq;

typedef struct {
    uint64_t key;
    int w, h;
    unsigned char *bgra; /* owned malloc buffer, NULL if failed */
    uint32_t gen;
} ThumbDone;

struct ThumbPool {
    char cache_dir[PATH_MAX];
    int evfd;

    /* Main-thread only RAM cache */
    CacheSlot cache[THUMB_CACHE_MAX];
    int cache_count;

    /* Shared worker queues */
    pthread_mutex_t mu;
    pthread_cond_t cv;
    pthread_t workers[THUMB_WORKERS];
    bool quit;
    uint32_t gen;

    ThumbReq queue[THUMB_QUEUE_MAX];
    int q_count;

    ThumbDone done[THUMB_QUEUE_MAX];
    int d_count;

    /* Lazy crash-isolated video helper (guarded by vid_mu) */
    pthread_mutex_t vid_mu;
    int vid_sock;
    pid_t vid_pid;
};

static uint64_t thumb_hash(const char *path, off_t size, time_t mtime, int px) {
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
        h ^= *p;
        h *= 1099511628211ULL;
    }
    uint64_t mix[3] = { (uint64_t)size, (uint64_t)mtime, (uint64_t)px };
    for (int i = 0; i < 3; i++) {
        h ^= mix[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void mkdir_p(const char *path) {
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

bool thumbs_supported_mime(const char *mime) {
    if (!mime || !*mime) return false;
    return strcmp(mime, "image/jpeg") == 0 ||
           strcmp(mime, "image/png") == 0 ||
           strcmp(mime, "image/webp") == 0 ||
           strcmp(mime, "image/svg+xml") == 0 ||
           strncmp(mime, "video/", 6) == 0;
}

/* Simple box-filter aspect-fit downscale from premultiplied BGRA to target_px max dimension */
static unsigned char *scale_bgra_fit(const unsigned char *src, int sw, int sh, int target_px,
                                     int *dw_out, int *dh_out) {
    if (sw <= 0 || sh <= 0 || target_px <= 0) return NULL;
    int dw = sw, dh = sh;
    if (sw > target_px || sh > target_px) {
        if (sw >= sh) {
            dw = target_px;
            dh = (int)((double)sh * (double)target_px / (double)sw + 0.5);
        } else {
            dh = target_px;
            dw = (int)((double)sw * (double)target_px / (double)sh + 0.5);
        }
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
    }

    cairo_surface_t *ss = cairo_image_surface_create_for_data(
        (unsigned char *)src, CAIRO_FORMAT_ARGB32, sw, sh, sw * 4);
    cairo_surface_t *ds = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, dw, dh);
    cairo_t *cr = cairo_create(ds);
    cairo_scale(cr, (double)dw / (double)sw, (double)dh / (double)sh);
    cairo_set_source_surface(cr, ss, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(ss);

    cairo_surface_flush(ds);
    size_t sz = (size_t)dw * (size_t)dh * 4;
    unsigned char *out = malloc(sz);
    if (out) {
        int stride = cairo_image_surface_get_stride(ds);
        unsigned char *ddata = cairo_image_surface_get_data(ds);
        for (int y = 0; y < dh; y++) {
            memcpy(out + (size_t)y * (size_t)dw * 4, ddata + (size_t)y * (size_t)stride, (size_t)dw * 4);
        }
    }
    cairo_surface_destroy(ds);
    *dw_out = dw;
    *dh_out = dh;
    return out;
}

static unsigned char *decode_jpeg(const char *path, int target_px, int *w_out, int *h_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long fsz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (fsz <= 0 || fsz > 64 * 1024 * 1024) { fclose(f); return NULL; }
    unsigned char *jbuf = malloc((size_t)fsz);
    if (!jbuf) { fclose(f); return NULL; }
    if (fread(jbuf, 1, (size_t)fsz, f) != (size_t)fsz) { free(jbuf); fclose(f); return NULL; }
    fclose(f);

    tjhandle tj = tjInitDecompress();
    if (!tj) { free(jbuf); return NULL; }
    int w = 0, h = 0, subsamp = 0, cs = 0;
    if (tjDecompressHeader3(tj, jbuf, (unsigned long)fsz, &w, &h, &subsamp, &cs) != 0 ||
        w <= 0 || h <= 0) {
        tjDestroy(tj);
        free(jbuf);
        return NULL;
    }

    /* Choose best DCT scaling factor >= target_px for ultra-fast SIMD decode */
    int nsf = 0;
    tjscalingfactor *sfs = tjGetScalingFactors(&nsf);
    int sw = w, sh = h;
    for (int i = 0; i < nsf; i++) {
        int cw = TJSCALED(w, sfs[i]);
        int ch = TJSCALED(h, sfs[i]);
        if ((cw >= target_px || ch >= target_px) && cw * ch < sw * sh) {
            sw = cw;
            sh = ch;
        }
    }

    unsigned char *raw = malloc((size_t)sw * (size_t)sh * 4);
    unsigned char *out = NULL;
    if (raw && tjDecompress2(tj, jbuf, (unsigned long)fsz, raw, sw, 0, sh,
                             TJPF_BGRA, TJFLAG_FASTDCT | TJFLAG_FASTUPSAMPLE) == 0) {
        out = scale_bgra_fit(raw, sw, sh, target_px, w_out, h_out);
    }
    free(raw);
    tjDestroy(tj);
    free(jbuf);
    return out;
}

static unsigned char *decode_png(const char *path, int target_px, int *w_out, int *h_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png) { fclose(f); return NULL; }
    png_infop info = png_create_info_struct(png);
    if (!info) { png_destroy_read_struct(&png, NULL, NULL); fclose(f); return NULL; }

    unsigned char *raw = NULL;
    png_bytep *rows = NULL;
    if (setjmp(png_jmpbuf(png))) {
        free(rows);
        free(raw);
        png_destroy_read_struct(&png, &info, NULL);
        fclose(f);
        return NULL;
    }

    png_init_io(png, f);
    png_read_info(png, info);
    png_uint_32 w = png_get_image_width(png, info);
    png_uint_32 h = png_get_image_height(png, info);
    if (w == 0 || h == 0 || w > 12000 || h > 12000) {
        png_destroy_read_struct(&png, &info, NULL);
        fclose(f);
        return NULL;
    }

    int ct = png_get_color_type(png, info);
    int bd = png_get_bit_depth(png, info);
    if (bd == 16) png_set_strip_16(png);
    if (ct == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
    if (ct == PNG_COLOR_TYPE_GRAY && bd < 8) png_set_expand_gray_1_2_4_to_8(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
    if (ct == PNG_COLOR_TYPE_GRAY || ct == PNG_COLOR_TYPE_GRAY_ALPHA) png_set_gray_to_rgb(png);
    if (!(ct & PNG_COLOR_MASK_ALPHA)) png_set_filler(png, 0xff, PNG_FILLER_AFTER);
    png_set_bgr(png);
    png_set_interlace_handling(png);
    png_read_update_info(png, info);

    raw = malloc((size_t)w * (size_t)h * 4);
    rows = malloc(sizeof(png_bytep) * h);
    if (!raw || !rows) {
        free(rows); free(raw);
        png_destroy_read_struct(&png, &info, NULL);
        fclose(f);
        return NULL;
    }
    for (png_uint_32 y = 0; y < h; y++) rows[y] = raw + (size_t)y * (size_t)w * 4;
    png_read_image(png, rows);
    png_destroy_read_struct(&png, &info, NULL);
    fclose(f);
    free(rows);

    /* Premultiply alpha for Cairo ARGB32 */
    size_t npx = (size_t)w * (size_t)h;
    for (size_t i = 0; i < npx; i++) {
        unsigned char *p = raw + i * 4;
        unsigned a = p[3];
        if (a < 255) {
            p[0] = (unsigned char)((p[0] * a + 127) / 255);
            p[1] = (unsigned char)((p[1] * a + 127) / 255);
            p[2] = (unsigned char)((p[2] * a + 127) / 255);
        }
    }

    unsigned char *out = scale_bgra_fit(raw, (int)w, (int)h, target_px, w_out, h_out);
    free(raw);
    return out;
}

static unsigned char *decode_webp(const char *path, int target_px, int *w_out, int *h_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long fsz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (fsz <= 0 || fsz > 64 * 1024 * 1024) { fclose(f); return NULL; }
    unsigned char *wbuf = malloc((size_t)fsz);
    if (!wbuf) { fclose(f); return NULL; }
    if (fread(wbuf, 1, (size_t)fsz, f) != (size_t)fsz) { free(wbuf); fclose(f); return NULL; }
    fclose(f);

    int w = 0, h = 0;
    if (!WebPGetInfo(wbuf, (size_t)fsz, &w, &h) || w <= 0 || h <= 0) {
        free(wbuf);
        return NULL;
    }

    WebPDecoderConfig cfg;
    if (!WebPInitDecoderConfig(&cfg)) { free(wbuf); return NULL; }
    int dw = w, dh = h;
    if (w > target_px || h > target_px) {
        if (w >= h) { dw = target_px; dh = (int)((double)h * target_px / w + 0.5); }
        else        { dh = target_px; dw = (int)((double)w * target_px / h + 0.5); }
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        cfg.options.use_scaling = 1;
        cfg.options.scaled_width = dw;
        cfg.options.scaled_height = dh;
    }
    cfg.output.colorspace = MODE_bgrA; /* premultiplied BGRA directly for Cairo! */
    unsigned char *out = NULL;
    if (WebPDecode(wbuf, (size_t)fsz, &cfg) == VP8_STATUS_OK) {
        size_t sz = (size_t)dw * (size_t)dh * 4;
        out = malloc(sz);
        if (out) {
            for (int y = 0; y < dh; y++) {
                memcpy(out + (size_t)y * (size_t)dw * 4,
                       cfg.output.u.RGBA.rgba + (size_t)y * (size_t)cfg.output.u.RGBA.stride,
                       (size_t)dw * 4);
            }
            *w_out = dw;
            *h_out = dh;
        }
    }
    WebPFreeDecBuffer(&cfg.output);
    free(wbuf);
    return out;
}

static unsigned char *decode_svg(const char *path, int target_px, int *w_out, int *h_out) {
    GError *err = NULL;
    RsvgHandle *h = rsvg_handle_new_from_file(path, &err);
    if (!h) { if (err) g_error_free(err); return NULL; }

    gdouble rw = target_px, rh = target_px;
    if (!rsvg_handle_get_intrinsic_size_in_pixels(h, &rw, &rh) || rw <= 0 || rh <= 0) {
        rw = target_px;
        rh = target_px;
    }
    int dw = target_px, dh = target_px;
    if (rw >= rh) dh = (int)(rh * target_px / rw + 0.5);
    else          dw = (int)(rw * target_px / rh + 0.5);
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;

    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, dw, dh);
    cairo_t *cr = cairo_create(s);
    RsvgRectangle vp = { 0, 0, (double)dw, (double)dh };
    gboolean ok = rsvg_handle_render_document(h, cr, &vp, &err);
    if (err) g_error_free(err);
    cairo_destroy(cr);
    g_object_unref(h);

    unsigned char *out = NULL;
    if (ok) {
        cairo_surface_flush(s);
        out = malloc((size_t)dw * (size_t)dh * 4);
        if (out) {
            int st = cairo_image_surface_get_stride(s);
            unsigned char *d = cairo_image_surface_get_data(s);
            for (int y = 0; y < dh; y++) {
                memcpy(out + (size_t)y * (size_t)dw * 4, d + (size_t)y * (size_t)st, (size_t)dw * 4);
            }
            *w_out = dw;
            *h_out = dh;
        }
    }
    cairo_surface_destroy(s);
    return out;
}

/* Lazy crash-isolated video thumbnail helper (wlfm-thumbd) */
static bool read_all_fd(int fd, void *buf, size_t n) {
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

static bool write_all_fd(int fd, const void *buf, size_t n) {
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

static bool ensure_thumbd_locked(ThumbPool *tp) {
    if (tp->vid_sock >= 0) return true;
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(sv[0]);
        close(sv[1]);
        return false;
    }
    if (pid == 0) {
        close(sv[0]);
        dup2(sv[1], STDIN_FILENO);
        dup2(sv[1], STDOUT_FILENO);
        close(sv[1]);
        /* Look next to our own binary first, then PATH */
        char exe[PATH_MAX], helper[PATH_MAX];
        ssize_t el = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        if (el > 0) {
            exe[el] = '\0';
            char *sl = strrchr(exe, '/');
            if (sl) {
                *sl = '\0';
                snprintf(helper, sizeof(helper), "%.3900s/wlfm-thumbd", exe);
                execl(helper, "wlfm-thumbd", (char *)NULL);
            }
        }
        execlp("wlfm-thumbd", "wlfm-thumbd", (char *)NULL);
        _exit(127);
    }
    close(sv[1]);
    tp->vid_sock = sv[0];
    tp->vid_pid = pid;
    return true;
}

static void kill_thumbd_locked(ThumbPool *tp) {
    if (tp->vid_sock >= 0) { close(tp->vid_sock); tp->vid_sock = -1; }
    if (tp->vid_pid > 0) {
        kill(tp->vid_pid, SIGTERM);
        waitpid(tp->vid_pid, NULL, 0);
        tp->vid_pid = -1;
    }
}

static unsigned char *decode_video_isolated(ThumbPool *tp, const char *path, int target_px,
                                            int *w_out, int *h_out) {
    pthread_mutex_lock(&tp->vid_mu);
    if (!ensure_thumbd_locked(tp)) {
        pthread_mutex_unlock(&tp->vid_mu);
        return NULL;
    }
    uint32_t req_hdr[2] = { (uint32_t)target_px, (uint32_t)strlen(path) };
    if (!write_all_fd(tp->vid_sock, req_hdr, sizeof(req_hdr)) ||
        !write_all_fd(tp->vid_sock, path, req_hdr[1])) {
        kill_thumbd_locked(tp);
        pthread_mutex_unlock(&tp->vid_mu);
        return NULL;
    }
    uint32_t rep[2] = {0, 0};
    if (!read_all_fd(tp->vid_sock, rep, sizeof(rep))) {
        kill_thumbd_locked(tp);
        pthread_mutex_unlock(&tp->vid_mu);
        return NULL;
    }
    if (rep[0] == 0 || rep[1] == 0 || rep[0] > 1024 || rep[1] > 1024) {
        pthread_mutex_unlock(&tp->vid_mu);
        return NULL;
    }
    size_t sz = (size_t)rep[0] * (size_t)rep[1] * 4;
    unsigned char *bgra = malloc(sz);
    if (!bgra || !read_all_fd(tp->vid_sock, bgra, sz)) {
        free(bgra);
        kill_thumbd_locked(tp);
        pthread_mutex_unlock(&tp->vid_mu);
        return NULL;
    }
    *w_out = (int)rep[0];
    *h_out = (int)rep[1];
    pthread_mutex_unlock(&tp->vid_mu);
    return bgra;
}

static unsigned char *load_disk_thumb(const char *cache_dir, uint64_t key, int *w_out, int *h_out) {
    if (!cache_dir[0]) return NULL;
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "%.3900s/%016llx.raw", cache_dir, (unsigned long long)key);
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    uint32_t hdr[3];
    if (fread(hdr, sizeof(uint32_t), 3, f) != 3 || hdr[0] != THUMB_MAGIC ||
        hdr[1] == 0 || hdr[2] == 0 || hdr[1] > 1024 || hdr[2] > 1024) {
        fclose(f);
        return NULL;
    }
    size_t sz = (size_t)hdr[1] * (size_t)hdr[2] * 4;
    unsigned char *bgra = malloc(sz);
    if (!bgra || fread(bgra, 1, sz, f) != sz) {
        free(bgra);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *w_out = (int)hdr[1];
    *h_out = (int)hdr[2];
    return bgra;
}

static void save_disk_thumb(const char *cache_dir, uint64_t key, int w, int h, const unsigned char *bgra) {
    if (!cache_dir[0] || !bgra) return;
    char p[PATH_MAX], tmp[PATH_MAX];
    snprintf(p, sizeof(p), "%.3900s/%016llx.raw", cache_dir, (unsigned long long)key);
    snprintf(tmp, sizeof(tmp), "%.3900s/%016llx.%d.tmp", cache_dir, (unsigned long long)key, (int)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    uint32_t hdr[3] = { THUMB_MAGIC, (uint32_t)w, (uint32_t)h };
    size_t sz = (size_t)w * (size_t)h * 4;
    bool ok = (fwrite(hdr, sizeof(uint32_t), 3, f) == 3 && fwrite(bgra, 1, sz, f) == sz);
    fclose(f);
    if (ok) rename(tmp, p);
    else unlink(tmp);
}

static void *thumb_worker(void *arg) {
    ThumbPool *tp = arg;
    for (;;) {
        pthread_mutex_lock(&tp->mu);
        while (tp->q_count == 0 && !tp->quit) pthread_cond_wait(&tp->cv, &tp->mu);
        if (tp->quit) {
            pthread_mutex_unlock(&tp->mu);
            break;
        }
        /* Pop highest-priority (lowest priority number) request matching current generation */
        int best = 0;
        for (int i = 1; i < tp->q_count; i++) {
            if (tp->queue[i].priority < tp->queue[best].priority) best = i;
        }
        ThumbReq req = tp->queue[best];
        tp->queue[best] = tp->queue[--tp->q_count];
        uint32_t cur_gen = tp->gen;
        pthread_mutex_unlock(&tp->mu);

        if (req.gen != cur_gen) continue;

        int w = 0, h = 0;
        unsigned char *bgra = load_disk_thumb(tp->cache_dir, req.key, &w, &h);
        if (!bgra) {
            if (strcmp(req.mime, "image/jpeg") == 0)
                bgra = decode_jpeg(req.path, req.target_px, &w, &h);
            else if (strcmp(req.mime, "image/png") == 0)
                bgra = decode_png(req.path, req.target_px, &w, &h);
            else if (strcmp(req.mime, "image/webp") == 0)
                bgra = decode_webp(req.path, req.target_px, &w, &h);
            else if (strcmp(req.mime, "image/svg+xml") == 0)
                bgra = decode_svg(req.path, req.target_px, &w, &h);
            else if (strncmp(req.mime, "video/", 6) == 0)
                bgra = decode_video_isolated(tp, req.path, req.target_px, &w, &h);

            if (bgra) save_disk_thumb(tp->cache_dir, req.key, w, h, bgra);
        }

        pthread_mutex_lock(&tp->mu);
        if (req.gen == tp->gen && tp->d_count < THUMB_QUEUE_MAX) {
            ThumbDone *d = &tp->done[tp->d_count++];
            d->key = req.key;
            d->w = w;
            d->h = h;
            d->bgra = bgra;
            d->gen = req.gen;
            uint64_t one = 1;
            ssize_t r = write(tp->evfd, &one, sizeof(one));
            (void)r;
        } else {
            free(bgra);
        }
        pthread_mutex_unlock(&tp->mu);
    }
    return NULL;
}

ThumbPool *thumbs_create(void) {
    ThumbPool *tp = calloc(1, sizeof(*tp));
    if (!tp) return NULL;
    tp->evfd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    tp->vid_sock = -1;
    tp->vid_pid = -1;
    tp->gen = 1;
    const char *home = getenv("HOME");
    if (home) {
        snprintf(tp->cache_dir, sizeof(tp->cache_dir), "%s/.cache/wlfm/thumbs", home);
        mkdir_p(tp->cache_dir);
    }
    pthread_mutex_init(&tp->mu, NULL);
    pthread_mutex_init(&tp->vid_mu, NULL);
    pthread_cond_init(&tp->cv, NULL);
    for (int i = 0; i < THUMB_WORKERS; i++) {
        pthread_create(&tp->workers[i], NULL, thumb_worker, tp);
    }
    return tp;
}

void thumbs_destroy(ThumbPool *tp) {
    if (!tp) return;
    pthread_mutex_lock(&tp->mu);
    tp->quit = true;
    pthread_cond_broadcast(&tp->cv);
    pthread_mutex_unlock(&tp->mu);
    for (int i = 0; i < THUMB_WORKERS; i++) pthread_join(tp->workers[i], NULL);

    pthread_mutex_lock(&tp->vid_mu);
    kill_thumbd_locked(tp);
    pthread_mutex_unlock(&tp->vid_mu);

    for (int i = 0; i < tp->d_count; i++) free(tp->done[i].bgra);
    for (int i = 0; i < tp->cache_count; i++) {
        if (tp->cache[i].surf) cairo_surface_destroy(tp->cache[i].surf);
    }
    if (tp->evfd >= 0) close(tp->evfd);
    pthread_mutex_destroy(&tp->mu);
    pthread_mutex_destroy(&tp->vid_mu);
    pthread_cond_destroy(&tp->cv);
    free(tp);
}

int thumbs_get_eventfd(const ThumbPool *tp) { return tp ? tp->evfd : -1; }

void thumbs_drain_eventfd(ThumbPool *tp) {
    if (!tp || tp->evfd < 0) return;
    uint64_t v;
    while (read(tp->evfd, &v, sizeof(v)) > 0) {}
}

void thumbs_invalidate_queue(ThumbPool *tp) {
    if (!tp) return;
    pthread_mutex_lock(&tp->mu);
    tp->gen++;
    tp->q_count = 0;
    for (int i = 0; i < tp->d_count; i++) free(tp->done[i].bgra);
    tp->d_count = 0;
    pthread_mutex_unlock(&tp->mu);
}

static CacheSlot *cache_find(ThumbPool *tp, uint64_t key) {
    for (int i = 0; i < tp->cache_count; i++) {
        if (tp->cache[i].key == key) return &tp->cache[i];
    }
    return NULL;
}

static void cache_insert(ThumbPool *tp, uint64_t key, int w, int h, cairo_surface_t *surf, bool failed) {
    CacheSlot *ex = cache_find(tp, key);
    if (ex) {
        if (ex->surf) cairo_surface_destroy(ex->surf);
        ex->w = w;
        ex->h = h;
        ex->surf = surf;
        ex->failed = failed;
        return;
    }
    if (tp->cache_count == THUMB_CACHE_MAX) {
        if (tp->cache[0].surf) cairo_surface_destroy(tp->cache[0].surf);
        memmove(&tp->cache[0], &tp->cache[1], sizeof(CacheSlot) * (THUMB_CACHE_MAX - 1));
        tp->cache_count--;
    }
    CacheSlot *s = &tp->cache[tp->cache_count++];
    s->key = key;
    s->w = w;
    s->h = h;
    s->surf = surf;
    s->failed = failed;
}

bool thumbs_harvest(ThumbPool *tp) {
    if (!tp) return false;
    ThumbDone local[THUMB_QUEUE_MAX];
    int n = 0;
    pthread_mutex_lock(&tp->mu);
    n = tp->d_count;
    if (n > 0) {
        memcpy(local, tp->done, (size_t)n * sizeof(ThumbDone));
        tp->d_count = 0;
    }
    pthread_mutex_unlock(&tp->mu);

    bool any = false;
    for (int i = 0; i < n; i++) {
        if (local[i].bgra && local[i].w > 0 && local[i].h > 0) {
            cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, local[i].w, local[i].h);
            int stride = cairo_image_surface_get_stride(surf);
            unsigned char *dst = cairo_image_surface_get_data(surf);
            for (int y = 0; y < local[i].h; y++) {
                memcpy(dst + (size_t)y * (size_t)stride,
                       local[i].bgra + (size_t)y * (size_t)local[i].w * 4,
                       (size_t)local[i].w * 4);
            }
            cairo_surface_mark_dirty(surf);
            cache_insert(tp, local[i].key, local[i].w, local[i].h, surf, false);
            any = true;
        } else {
            cache_insert(tp, local[i].key, 0, 0, NULL, true);
        }
        free(local[i].bgra);
    }
    return any;
}

cairo_surface_t *thumbs_get_or_request(ThumbPool *tp, const char *path, const char *mime,
                                       off_t size, time_t mtime, int target_px, int priority) {
    if (!tp || !path || !thumbs_supported_mime(mime) || target_px <= 0) return NULL;
    uint64_t key = thumb_hash(path, size, mtime, target_px);

    CacheSlot *s = cache_find(tp, key);
    if (s) return s->failed ? NULL : s->surf;

    /* Enqueue async decode if not already queued */
    pthread_mutex_lock(&tp->mu);
    bool exists = false;
    for (int i = 0; i < tp->q_count; i++) {
        if (tp->queue[i].key == key) {
            if (priority < tp->queue[i].priority) tp->queue[i].priority = priority;
            exists = true;
            break;
        }
    }
    if (!exists && tp->q_count < THUMB_QUEUE_MAX) {
        ThumbReq *r = &tp->queue[tp->q_count++];
        r->key = key;
        snprintf(r->path, sizeof(r->path), "%s", path);
        snprintf(r->mime, sizeof(r->mime), "%s", mime);
        r->target_px = target_px;
        r->priority = priority;
        r->gen = tp->gen;
        pthread_cond_signal(&tp->cv);
    }
    pthread_mutex_unlock(&tp->mu);
    return NULL;
}

void thumbs_cache_stats(const ThumbPool *tp, uint64_t *bytes_out, int *files_out) {
    uint64_t b = 0;
    int cnt = 0;
    if (tp && tp->cache_dir[0]) {
        DIR *d = opendir(tp->cache_dir);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (de->d_name[0] == '.') continue;
                char p[PATH_MAX];
                snprintf(p, sizeof(p), "%.3800s/%s", tp->cache_dir, de->d_name);
                struct stat st;
                if (stat(p, &st) == 0 && S_ISREG(st.st_mode)) {
                    b += (uint64_t)st.st_size;
                    cnt++;
                }
            }
            closedir(d);
        }
    }
    if (bytes_out) *bytes_out = b;
    if (files_out) *files_out = cnt;
}

void thumbs_clear_cache(ThumbPool *tp) {
    if (!tp) return;
    thumbs_invalidate_queue(tp);
    for (int i = 0; i < tp->cache_count; i++) {
        if (tp->cache[i].surf) cairo_surface_destroy(tp->cache[i].surf);
    }
    tp->cache_count = 0;
    if (tp->cache_dir[0]) {
        DIR *d = opendir(tp->cache_dir);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (de->d_name[0] == '.') continue;
                char p[PATH_MAX];
                snprintf(p, sizeof(p), "%.3800s/%s", tp->cache_dir, de->d_name);
                unlink(p);
            }
            closedir(d);
        }
    }
}
