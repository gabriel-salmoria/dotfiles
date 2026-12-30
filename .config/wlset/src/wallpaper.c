#define _GNU_SOURCE
#include "wallpaper.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <png.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <turbojpeg.h>
#include <unistd.h>

#define THUMB_W 320
#define THUMB_H 180

typedef struct {
    int idx;
    char src[PATH_MAX];
    char dst[PATH_MAX];
} ThumbJob;

typedef struct {
    int idx;
    unsigned char *bgra;
    int w, h;
    bool ok;
} ThumbDone;

struct WallStore {
    WallItem items[MAX_WALLPAPERS];
    int n_items;
    int active_idx;
    char wall_dir[PATH_MAX];
    char cache_dir[PATH_MAX];
    char state_link[PATH_MAX];
    char active_path[PATH_MAX];
    uint64_t lru_clock;

    int efd;
    pthread_t th;
    bool th_started;
    bool stop;
    pthread_mutex_t mu;
    pthread_cond_t cv;

    ThumbJob q[MAX_WALLPAPERS];
    int q_head, q_tail;
    ThumbDone done[MAX_WALLPAPERS];
    int d_head, d_tail;
};

static bool is_img_ext(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0 ||
           strcasecmp(dot, ".png") == 0 || strcasecmp(dot, ".webp") == 0;
}

static unsigned char *decode_jpeg_scaled(const char *path, int max_w, int max_h, int *ow, int *oh) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 64L * 1024 * 1024) { fclose(f); return NULL; }
    unsigned char *buf = malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); free(buf); return NULL; }
    fclose(f);

    tjhandle tj = tjInitDecompress();
    if (!tj) { free(buf); return NULL; }
    int w = 0, h = 0, subs = 0, cs = 0;
    if (tjDecompressHeader3(tj, buf, (unsigned long)sz, &w, &h, &subs, &cs) != 0 || w <= 0 || h <= 0) {
        tjDestroy(tj); free(buf); return NULL;
    }

    int nsf = 0;
    tjscalingfactor *sfs = tjGetScalingFactors(&nsf);
    int dw = w, dh = h;
    for (int i = 0; i < nsf; i++) {
        int tw = TJSCALED(w, sfs[i]);
        int th = TJSCALED(h, sfs[i]);
        if (tw >= max_w && th >= max_h && tw * th < dw * dh) {
            dw = tw; dh = th;
        }
    }
    unsigned char *raw = malloc((size_t)dw * (size_t)dh * 4);
    if (!raw) { tjDestroy(tj); free(buf); return NULL; }
    if (tjDecompress2(tj, buf, (unsigned long)sz, raw, dw, dw * 4, dh, TJPF_BGRX, TJFLAG_FASTDCT) != 0) {
        free(raw); tjDestroy(tj); free(buf); return NULL;
    }
    tjDestroy(tj);
    free(buf);
    *ow = dw; *oh = dh;
    return raw;
}

static unsigned char *decode_png_rgba(const char *path, int *ow, int *oh) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    unsigned char sig[8];
    if (fread(sig, 1, 8, f) != 8 || png_sig_cmp(sig, 0, 8) != 0) { fclose(f); return NULL; }
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png) { fclose(f); return NULL; }
    png_infop info = png_create_info_struct(png);
    if (!info) { png_destroy_read_struct(&png, NULL, NULL); fclose(f); return NULL; }
    if (setjmp(png_jmpbuf(png))) { png_destroy_read_struct(&png, &info, NULL); fclose(f); return NULL; }
    png_init_io(png, f);
    png_set_sig_bytes(png, 8);
    png_read_info(png, info);
    png_uint_32 w = png_get_image_width(png, info);
    png_uint_32 h = png_get_image_height(png, info);
    int ct = png_get_color_type(png, info);
    int bd = png_get_bit_depth(png, info);
    if (w == 0 || h == 0 || w > 12000 || h > 12000) {
        png_destroy_read_struct(&png, &info, NULL); fclose(f); return NULL;
    }
    if (bd == 16) png_set_strip_16(png);
    if (ct == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
    if (ct == PNG_COLOR_TYPE_GRAY && bd < 8) png_set_expand_gray_1_2_4_to_8(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
    if (ct == PNG_COLOR_TYPE_GRAY || ct == PNG_COLOR_TYPE_GRAY_ALPHA) png_set_gray_to_rgb(png);
    png_set_bgr(png);
    if (!(ct & PNG_COLOR_MASK_ALPHA)) png_set_filler(png, 0xff, PNG_FILLER_AFTER);
    png_read_update_info(png, info);

    unsigned char *raw = malloc((size_t)w * (size_t)h * 4);
    png_bytep *rows = malloc((size_t)h * sizeof(png_bytep));
    if (!raw || !rows) { free(raw); free(rows); png_destroy_read_struct(&png, &info, NULL); fclose(f); return NULL; }
    for (png_uint_32 y = 0; y < h; y++) rows[y] = raw + (size_t)y * (size_t)w * 4;
    png_read_image(png, rows);
    free(rows);
    png_destroy_read_struct(&png, &info, NULL);
    fclose(f);
    *ow = (int)w; *oh = (int)h;
    return raw;
}

/* Downscale cover-fit into exact THUMB_W x THUMB_H BGRA + save cached JPEG */
static unsigned char *make_cover_thumb(const unsigned char *src, int sw, int sh, const char *cache_jpg) {
    unsigned char *dst = malloc((size_t)THUMB_W * (size_t)THUMB_H * 4);
    if (!dst) return NULL;
    cairo_surface_t *s_in = cairo_image_surface_create_for_data((unsigned char *)src, CAIRO_FORMAT_RGB24, sw, sh, sw * 4);
    cairo_surface_t *s_out = cairo_image_surface_create_for_data(dst, CAIRO_FORMAT_RGB24, THUMB_W, THUMB_H, THUMB_W * 4);
    cairo_t *cr = cairo_create(s_out);
    double sc = fmax((double)THUMB_W / (double)sw, (double)THUMB_H / (double)sh);
    double dw = sw * sc, dh = sh * sc;
    cairo_translate(cr, (THUMB_W - dw) * 0.5, (THUMB_H - dh) * 0.5);
    cairo_scale(cr, sc, sc);
    cairo_set_source_surface(cr, s_in, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(s_out);
    cairo_surface_destroy(s_out);
    cairo_surface_destroy(s_in);

    if (cache_jpg && cache_jpg[0]) {
        tjhandle tj = tjInitCompress();
        if (tj) {
            unsigned char *jbuf = NULL;
            unsigned long jsz = 0;
            if (tjCompress2(tj, dst, THUMB_W, THUMB_W * 4, THUMB_H, TJPF_BGRX,
                            &jbuf, &jsz, TJSAMP_420, 84, TJFLAG_FASTDCT) == 0 && jbuf) {
                char tmp[PATH_MAX];
                snprintf(tmp, sizeof(tmp), "%.3900s.tmp.%d", cache_jpg, (int)getpid());
                FILE *f = fopen(tmp, "wb");
                if (f) {
                    if (fwrite(jbuf, 1, jsz, f) == jsz && fclose(f) == 0) {
                        rename(tmp, cache_jpg);
                    } else {
                        fclose(f);
                        unlink(tmp);
                    }
                }
                tjFree(jbuf);
            }
            tjDestroy(tj);
        }
    }
    return dst;
}

static void *thumb_worker(void *arg) {
    WallStore *ws = arg;
    for (;;) {
        pthread_mutex_lock(&ws->mu);
        while (!ws->stop && ws->q_head == ws->q_tail) {
            pthread_cond_wait(&ws->cv, &ws->mu);
        }
        if (ws->stop) { pthread_mutex_unlock(&ws->mu); break; }
        ThumbJob job = ws->q[ws->q_head];
        ws->q_head = (ws->q_head + 1) % MAX_WALLPAPERS;
        pthread_mutex_unlock(&ws->mu);

        int w = 0, h = 0;
        unsigned char *bgra = NULL;
        bool from_cache = false;
        if (job.dst[0] && access(job.dst, R_OK) == 0) {
            bgra = decode_jpeg_scaled(job.dst, THUMB_W, THUMB_H, &w, &h);
            if (bgra) from_cache = true;
        }
        if (!bgra) {
            const char *dot = strrchr(job.src, '.');
            unsigned char *raw = NULL;
            if (dot && strcasecmp(dot, ".png") == 0) raw = decode_png_rgba(job.src, &w, &h);
            else raw = decode_jpeg_scaled(job.src, THUMB_W, THUMB_H, &w, &h);
            if (raw) {
                bgra = make_cover_thumb(raw, w, h, job.dst);
                free(raw);
                w = THUMB_W; h = THUMB_H;
            }
        }
        (void)from_cache;

        pthread_mutex_lock(&ws->mu);
        int next_tail = (ws->d_tail + 1) % MAX_WALLPAPERS;
        if (next_tail != ws->d_head) {
            ws->done[ws->d_tail] = (ThumbDone){ .idx = job.idx, .bgra = bgra, .w = w, .h = h, .ok = (bgra != NULL) };
            ws->d_tail = next_tail;
        } else {
            free(bgra);
        }
        pthread_mutex_unlock(&ws->mu);

        uint64_t one = 1;
        ssize_t wr = write(ws->efd, &one, sizeof(one));
        (void)wr;
    }
    return NULL;
}

static int cmp_wall(const void *a, const void *b) {
    const WallItem *wa = a, *wb = b;
    return strcasecmp(wa->name, wb->name);
}

static void evict_lru_if_needed(WallStore *ws) {
    int loaded = 0;
    for (int i = 0; i < ws->n_items; i++) if (ws->items[i].surf) loaded++;
    while (loaded >= WALL_LRU_MAX) {
        int victim = -1;
        uint64_t oldest = UINT64_MAX;
        for (int i = 0; i < ws->n_items; i++) {
            if (ws->items[i].surf && i != ws->active_idx && ws->items[i].last_use < oldest) {
                oldest = ws->items[i].last_use;
                victim = i;
            }
        }
        if (victim < 0) break;
        cairo_surface_destroy(ws->items[victim].surf);
        ws->items[victim].surf = NULL;
        ws->items[victim].thumb_queued = false;
        loaded--;
    }
}

void wall_store_refresh_active(WallStore *ws) {
    if (!ws) return;
    ws->active_idx = -1;
    ws->active_path[0] = '\0';
    char resolved[PATH_MAX];
    if (realpath(ws->state_link, resolved)) {
        snprintf(ws->active_path, sizeof(ws->active_path), "%s", resolved);
        const char *rbase = strrchr(resolved, '/');
        rbase = rbase ? rbase + 1 : resolved;
        for (int i = 0; i < ws->n_items; i++) {
            char it_real[PATH_MAX];
            if (strcmp(ws->items[i].path, resolved) == 0 ||
                (realpath(ws->items[i].path, it_real) && strcmp(it_real, resolved) == 0) ||
                strcmp(ws->items[i].name, rbase) == 0) {
                ws->active_idx = i;
                break;
            }
        }
    }
}

void wall_store_rescan(WallStore *ws) {
    if (!ws) return;
    pthread_mutex_lock(&ws->mu);
    ws->q_head = ws->q_tail = 0;
    while (ws->d_head != ws->d_tail) {
        free(ws->done[ws->d_head].bgra);
        ws->d_head = (ws->d_head + 1) % MAX_WALLPAPERS;
    }
    pthread_mutex_unlock(&ws->mu);

    for (int i = 0; i < ws->n_items; i++) {
        if (ws->items[i].surf) cairo_surface_destroy(ws->items[i].surf);
    }
    ws->n_items = 0;

    DIR *d = opendir(ws->wall_dir);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL && ws->n_items < MAX_WALLPAPERS) {
            if (de->d_name[0] == '.' || !is_img_ext(de->d_name)) continue;
            WallItem *it = &ws->items[ws->n_items];
            memset(it, 0, sizeof(*it));
            snprintf(it->name, sizeof(it->name), "%.127s", de->d_name);
            snprintf(it->path, sizeof(it->path), "%.3800s/%.127s", ws->wall_dir, de->d_name);
            struct stat st;
            if (stat(it->path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
            it->mtime = (int64_t)st.st_mtime;
            it->size = (int64_t)st.st_size;
            snprintf(it->thumb_path, sizeof(it->thumb_path), "%.3600s/%.127s_%lld_%lld.jpg",
                     ws->cache_dir, de->d_name, (long long)it->mtime, (long long)it->size);
            ws->n_items++;
        }
        closedir(d);
    }
    if (ws->n_items > 1) qsort(ws->items, (size_t)ws->n_items, sizeof(WallItem), cmp_wall);
    wall_store_refresh_active(ws);

    /* Move active wallpaper to slot 0 so Overview's 5-thumb strip always leads with active */
    if (ws->active_idx > 0) {
        WallItem active = ws->items[ws->active_idx];
        memmove(&ws->items[1], &ws->items[0], (size_t)ws->active_idx * sizeof(WallItem));
        ws->items[0] = active;
        ws->active_idx = 0;
    }
}

WallStore *wall_store_create(void) {
    WallStore *ws = calloc(1, sizeof(*ws));
    if (!ws) return NULL;
    ws->active_idx = -1;
    ws->efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    pthread_mutex_init(&ws->mu, NULL);
    pthread_cond_init(&ws->cv, NULL);

    const char *home = getenv("HOME");
    const char *xdg_cache = getenv("XDG_CACHE_HOME");
    const char *xdg_state = getenv("XDG_STATE_HOME");
    snprintf(ws->wall_dir, sizeof(ws->wall_dir), "%s/Pictures/Wallpapers", home ? home : "/tmp");
    if (xdg_cache && xdg_cache[0]) snprintf(ws->cache_dir, sizeof(ws->cache_dir), "%s/wallpick", xdg_cache);
    else snprintf(ws->cache_dir, sizeof(ws->cache_dir), "%s/.cache/wallpick", home ? home : "/tmp");
    if (xdg_state && xdg_state[0]) snprintf(ws->state_link, sizeof(ws->state_link), "%s/current-wallpaper", xdg_state);
    else snprintf(ws->state_link, sizeof(ws->state_link), "%s/.local/state/current-wallpaper", home ? home : "/tmp");

    mkdir(ws->cache_dir, 0755);
    wall_store_rescan(ws);

    if (pthread_create(&ws->th, NULL, thumb_worker, ws) == 0) {
        ws->th_started = true;
    }
    return ws;
}

void wall_store_destroy(WallStore *ws) {
    if (!ws) return;
    if (ws->th_started) {
        pthread_mutex_lock(&ws->mu);
        ws->stop = true;
        pthread_cond_signal(&ws->cv);
        pthread_mutex_unlock(&ws->mu);
        pthread_join(ws->th, NULL);
    }
    while (ws->d_head != ws->d_tail) {
        free(ws->done[ws->d_head].bgra);
        ws->d_head = (ws->d_head + 1) % MAX_WALLPAPERS;
    }
    for (int i = 0; i < ws->n_items; i++) {
        if (ws->items[i].surf) cairo_surface_destroy(ws->items[i].surf);
    }
    if (ws->efd >= 0) close(ws->efd);
    pthread_mutex_destroy(&ws->mu);
    pthread_cond_destroy(&ws->cv);
    free(ws);
}

int wall_store_get_fd(const WallStore *ws) { return ws ? ws->efd : -1; }
int wall_store_count(const WallStore *ws) { return ws ? ws->n_items : 0; }
const WallItem *wall_store_item(const WallStore *ws, int idx) {
    if (!ws || idx < 0 || idx >= ws->n_items) return NULL;
    return &ws->items[idx];
}
int wall_store_active_idx(const WallStore *ws) { return ws ? ws->active_idx : -1; }
const char *wall_store_active_path(const WallStore *ws) { return ws ? ws->active_path : ""; }

static void free_bgra_cb(void *p) { free(p); }
static const cairo_user_data_key_t BGRA_KEY;

bool wall_store_drain_ready(WallStore *ws) {
    if (!ws) return false;
    uint64_t v = 0;
    ssize_t rr = read(ws->efd, &v, sizeof(v));
    (void)rr;
    bool changed = false;

    for (;;) {
        pthread_mutex_lock(&ws->mu);
        if (ws->d_head == ws->d_tail) {
            pthread_mutex_unlock(&ws->mu);
            break;
        }
        ThumbDone d = ws->done[ws->d_head];
        ws->d_head = (ws->d_head + 1) % MAX_WALLPAPERS;
        pthread_mutex_unlock(&ws->mu);

        if (d.idx >= 0 && d.idx < ws->n_items && d.ok && d.bgra) {
            evict_lru_if_needed(ws);
            WallItem *it = &ws->items[d.idx];
            if (it->surf) cairo_surface_destroy(it->surf);
            it->surf = cairo_image_surface_create_for_data(d.bgra, CAIRO_FORMAT_RGB24, d.w, d.h, d.w * 4);
            cairo_surface_set_user_data(it->surf, &BGRA_KEY, d.bgra, free_bgra_cb);
            it->last_use = ++ws->lru_clock;
            it->thumb_failed = false;
            changed = true;
        } else {
            free(d.bgra);
            if (d.idx >= 0 && d.idx < ws->n_items) ws->items[d.idx].thumb_failed = true;
        }
    }
    return changed;
}

cairo_surface_t *wall_store_get_thumb(WallStore *ws, int idx) {
    if (!ws || idx < 0 || idx >= ws->n_items) return NULL;
    WallItem *it = &ws->items[idx];
    if (it->surf) {
        it->last_use = ++ws->lru_clock;
        return it->surf;
    }
    if (!it->thumb_queued && !it->thumb_failed && ws->th_started) {
        it->thumb_queued = true;
        pthread_mutex_lock(&ws->mu);
        int nt = (ws->q_tail + 1) % MAX_WALLPAPERS;
        if (nt != ws->q_head) {
            ThumbJob *j = &ws->q[ws->q_tail];
            j->idx = idx;
            memcpy(j->src, it->path, sizeof(j->src));
            memcpy(j->dst, it->thumb_path, sizeof(j->dst));
            ws->q_tail = nt;
            pthread_cond_signal(&ws->cv);
        }
        pthread_mutex_unlock(&ws->mu);
    }
    return NULL;
}

static void spawn_detached(char *const argv[]) {
    pid_t p = fork();
    if (p == 0) {
        setsid();
        pid_t p2 = fork();
        if (p2 == 0) {
            freopen("/dev/null", "r", stdin);
            freopen("/dev/null", "w", stdout);
            freopen("/dev/null", "w", stderr);
            execvp(argv[0], argv);
            _exit(127);
        }
        _exit(0);
    }
    if (p > 0) {
        int st = 0;
        waitpid(p, &st, 0);
    }
}

bool wall_store_apply(WallStore *ws, int idx, const char *fit_mode) {
    if (!ws || idx < 0 || idx >= ws->n_items) return false;
    const char *path = ws->items[idx].path;

    /* Atomically update ~/.local/state/current-wallpaper symlink */
    char tmp_link[PATH_MAX];
    snprintf(tmp_link, sizeof(tmp_link), "%.3900s.tmp.%d", ws->state_link, (int)getpid());
    unlink(tmp_link);
    if (symlink(path, tmp_link) == 0) {
        rename(tmp_link, ws->state_link);
    }
    ws->active_idx = idx;
    snprintf(ws->active_path, sizeof(ws->active_path), "%s", path);

    const char *mode = (fit_mode && *fit_mode) ? fit_mode : "fill";
    if (strcmp(mode, "fill") == 0) {
        /* Reuse wallpick's native silky transition + swaybg handoff */
        const char *home = getenv("HOME");
        char wp[PATH_MAX];
        snprintf(wp, sizeof(wp), "%s/.local/bin/wallpick", home ? home : "/usr");
        if (access(wp, X_OK) == 0) {
            char *av[] = { wp, "--transition", (char *)path, "0.5", "0.5", NULL };
            spawn_detached(av);
            return true;
        }
    }

    /* Non-fill fit mode or fallback: direct swaybg swap */
    char cmd[PATH_MAX + 128];
    snprintf(cmd, sizeof(cmd),
             "old=$(pgrep -x swaybg || true); swaybg -m %s -i \"$1\" >/dev/null 2>&1 & "
             "sleep 0.15; [ -n \"$old\" ] && kill $old 2>/dev/null || true", mode);
    char *av[] = { "sh", "-c", cmd, "_", (char *)path, NULL };
    spawn_detached(av);
    return true;
}

bool wall_store_delete(WallStore *ws, int idx) {
    if (!ws || idx < 0 || idx >= ws->n_items) return false;
    if (unlink(ws->items[idx].path) != 0) return false;
    if (ws->items[idx].thumb_path[0]) unlink(ws->items[idx].thumb_path);
    wall_store_rescan(ws);
    return true;
}

void wall_store_preview_lock(void) {
    const char *home = getenv("HOME");
    char bin[PATH_MAX];
    snprintf(bin, sizeof(bin), "%s/.local/bin/lockwl", home ? home : "/usr");
    char *av[] = { bin, "--preview", NULL };
    spawn_detached(av);
}
