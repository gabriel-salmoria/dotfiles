/*
 * wallpick — Pure-Wayland wallpaper gallery built on wl_card.h
 * Zero GTK, zero hardcoded colors (reads ~/.config/wl-widgets/theme.conf), 0 MB idle.
 */

#define _GNU_SOURCE
#include "wl_card.h"

#include <dirent.h>
#include <jpeglib.h>
#include <pthread.h>
#include <sys/wait.h>

#define THUMB_W  360
#define THUMB_H  202
#define COLS     3
#define VIS_ROWS 3
#define CELL_W   264.0
#define CELL_H   148.0
#define GAP      14.0
#define PAD_X    20.0
#define PAD_TOP  18.0
#define PAD_BOT  18.0
#define HEADER_H 34.0

typedef struct {
    char *path;
    char *name;
    char *fname;
    char *cache_path;
    cairo_surface_t *surf;
    int surf_w;
    int surf_h;
    bool is_current;
} WallItem;

typedef struct {
    WallItem *items;
    size_t count;
    size_t *filtered;
    size_t fcount;

    char filter[128];
    size_t filter_len;

    int selected;
    int hovered;
    double scroll_y;
    double max_scroll;
    bool initial_scroll_done;

    double grid_x, grid_y, grid_w, grid_h;

    char wall_dir[PATH_MAX];
    char cache_dir[PATH_MAX];
    char state_link[PATH_MAX];
    char current_real[PATH_MAX];
} WallState;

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

static bool has_img_ext(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return strcasecmp(dot, ".png") == 0 || strcasecmp(dot, ".jpg") == 0 ||
           strcasecmp(dot, ".jpeg") == 0 || strcasecmp(dot, ".webp") == 0 ||
           strcasecmp(dot, ".jxl") == 0 || strcasecmp(dot, ".bmp") == 0;
}

static bool contains_icase(const char *hay, const char *needle) {
    if (!needle[0]) return true;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return true;
    }
    return false;
}

static int cmp_wall(const void *a, const void *b) {
    return strcasecmp(((const WallItem *)a)->fname, ((const WallItem *)b)->fname);
}

static cairo_surface_t *load_jpeg_surface(const char *path, int *out_w, int *out_h) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    struct jpeg_decompress_struct cinfo;
    struct jpeg_error_mgr jerr;
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_decompress(&cinfo);
    jpeg_stdio_src(&cinfo, fp);
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&cinfo);
        fclose(fp);
        return NULL;
    }
    cinfo.out_color_space = JCS_EXT_BGRX;
    jpeg_start_decompress(&cinfo);

    int w = (int)cinfo.output_width;
    int h = (int)cinfo.output_height;
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
    unsigned char *dst = cairo_image_surface_get_data(surf);
    int stride = cairo_image_surface_get_stride(surf);
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW row = dst + (size_t)cinfo.output_scanline * (size_t)stride;
        jpeg_read_scanlines(&cinfo, &row, 1);
    }
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    fclose(fp);
    cairo_surface_mark_dirty(surf);
    *out_w = w;
    *out_h = h;
    return surf;
}

static void build_thumbnail_ffmpeg(const char *src_path, const char *dst_path) {
    char tmp_path[PATH_MAX + 32];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%d.jpg", dst_path, (int)getpid());
    if (n <= 0 || (size_t)n >= sizeof(tmp_path)) return;

    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        char vf[192];
        snprintf(vf, sizeof(vf),
                 "scale=%d:%d:force_original_aspect_ratio=increase,crop=%d:%d,format=rgb24,format=yuvj420p",
                 THUMB_W, THUMB_H, THUMB_W, THUMB_H);
        char *argv[] = {
            "ffmpeg", "-v", "error", "-y", "-i", (char *)src_path,
            "-vf", vf, "-frames:v", "1", "-q:v", "3", tmp_path, NULL
        };
        execvp("ffmpeg", argv);
        _exit(127);
    } else if (pid > 0) {
        int status = 0;
        waitpid(pid, &status, 0);
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0) rename(tmp_path, dst_path);
        else unlink(tmp_path);
    }
}

typedef struct { WallItem *items; size_t count; size_t tid; size_t nthreads; } ThumbJob;

static void *thumb_worker(void *arg) {
    ThumbJob *j = (ThumbJob *)arg;
    for (size_t i = j->tid; i < j->count; i += j->nthreads) {
        WallItem *it = &j->items[i];
        if (access(it->cache_path, R_OK) != 0) build_thumbnail_ffmpeg(it->path, it->cache_path);
        if (access(it->cache_path, R_OK) == 0) it->surf = load_jpeg_surface(it->cache_path, &it->surf_w, &it->surf_h);
    }
    return NULL;
}

static void load_all_thumbs(WallState *s) {
    if (s->count == 0) return;
    size_t nt = s->count < 4 ? s->count : 4;
    pthread_t th[4];
    ThumbJob jobs[4];
    for (size_t t = 0; t < nt; t++) {
        jobs[t] = (ThumbJob){ s->items, s->count, t, nt };
        if (t > 0) pthread_create(&th[t], NULL, thumb_worker, &jobs[t]);
    }
    thumb_worker(&jobs[0]);
    for (size_t t = 1; t < nt; t++) pthread_join(th[t], NULL);
}

static void scan_wallpapers(WallState *s) {
    DIR *dir = opendir(s->wall_dir);
    if (!dir) return;
    size_t cap = 32;
    s->items = calloc(cap, sizeof(WallItem));
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (de->d_name[0] == '.' || !has_img_ext(de->d_name)) continue;
        char full[PATH_MAX + 300];
        int fn = snprintf(full, sizeof(full), "%s/%s", s->wall_dir, de->d_name);
        if (fn <= 0 || (size_t)fn >= sizeof(full)) continue;
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (s->count == cap) {
            cap *= 2;
            s->items = realloc(s->items, cap * sizeof(WallItem));
        }
        WallItem *it = &s->items[s->count++];
        memset(it, 0, sizeof(*it));
        it->path = strdup(full);
        it->fname = strdup(de->d_name);
        const char *dot = strrchr(de->d_name, '.');
        it->name = strndup(de->d_name, dot ? (size_t)(dot - de->d_name) : strlen(de->d_name));
        char cpath[PATH_MAX + 320];
        snprintf(cpath, sizeof(cpath), "%s/%s_%lld_%lld.jpg",
                 s->cache_dir, de->d_name, (long long)st.st_mtime, (long long)st.st_size);
        it->cache_path = strdup(cpath);
        char realp[PATH_MAX];
        if (s->current_real[0] && realpath(full, realp) && strcmp(realp, s->current_real) == 0)
            it->is_current = true;
    }
    closedir(dir);
    if (s->count > 1) qsort(s->items, s->count, sizeof(WallItem), cmp_wall);
    s->filtered = calloc(s->count > 0 ? s->count : 1, sizeof(size_t));
}

static void collect_swaybg_pids(pid_t *pids, size_t max_pids, size_t *out_n) {
    *out_n = 0;
    DIR *proc = opendir("/proc");
    if (!proc) return;
    struct dirent *de;
    while ((de = readdir(proc)) != NULL && *out_n < max_pids) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        char cfile[300];
        snprintf(cfile, sizeof(cfile), "/proc/%s/comm", de->d_name);
        FILE *f = fopen(cfile, "r");
        if (!f) continue;
        char comm[32] = {0};
        if (fgets(comm, sizeof(comm), f)) {
            comm[strcspn(comm, "\r\n")] = '\0';
            if (strcmp(comm, "swaybg") == 0) pids[(*out_n)++] = (pid_t)strtol(de->d_name, NULL, 10);
        }
        fclose(f);
    }
    closedir(proc);
}

/* ---------- Zero-overhead one-shot growing-circle wallpaper transition ---------- */

static volatile sig_atomic_t g_trans_stop = 0;
static void trans_sig_handler(int sig) { (void)sig; g_trans_stop = 1; }

static cairo_surface_t *load_jpeg_fast_for_size(const char *path, int target_w, int target_h) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    struct jpeg_decompress_struct cinfo;
    struct jpeg_error_mgr jerr;
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_decompress(&cinfo);
    jpeg_stdio_src(&cinfo, fp);
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&cinfo);
        fclose(fp);
        return NULL;
    }
    /* Fast DCT prescale when source JPEG is >= 2x larger than display output */
    if (target_w > 0 && target_h > 0) {
        if ((int)cinfo.image_width >= target_w * 4 && (int)cinfo.image_height >= target_h * 4) {
            cinfo.scale_num = 1; cinfo.scale_denom = 4;
        } else if ((int)cinfo.image_width >= target_w * 2 && (int)cinfo.image_height >= target_h * 2) {
            cinfo.scale_num = 1; cinfo.scale_denom = 2;
        }
    }
    cinfo.out_color_space = JCS_EXT_BGRX;
    jpeg_start_decompress(&cinfo);

    int w = (int)cinfo.output_width;
    int h = (int)cinfo.output_height;
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
    unsigned char *dst = cairo_image_surface_get_data(surf);
    int stride = cairo_image_surface_get_stride(surf);
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW row = dst + (size_t)cinfo.output_scanline * (size_t)stride;
        jpeg_read_scanlines(&cinfo, &row, 1);
    }
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    fclose(fp);
    cairo_surface_mark_dirty(surf);
    return surf;
}

static cairo_surface_t *load_image_full(const char *path, int target_w, int target_h) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    unsigned char m[4] = {0};
    size_t nr = fread(m, 1, 4, f);
    fclose(f);
    if (nr < 4) return NULL;
    if (m[0] == 0x89 && m[1] == 'P' && m[2] == 'N' && m[3] == 'G') {
        cairo_surface_t *s = cairo_image_surface_create_from_png(path);
        if (s && cairo_surface_status(s) == CAIRO_STATUS_SUCCESS) return s;
        if (s) cairo_surface_destroy(s);
        return NULL;
    }
    if (m[0] == 0xFF && m[1] == 0xD8) {
        return load_jpeg_fast_for_size(path, target_w, target_h);
    }
    return NULL;
}

/* Compute deterministic cache path for an exact-resolution pre-scaled wallpaper JPEG */
static bool bg_cache_path(const char *src_path, int pw, int ph, char *out, size_t sz) {
    char realp[PATH_MAX];
    const char *p = realpath(src_path, realp) ? realp : src_path;
    struct stat st;
    if (stat(p, &st) != 0) return false;
    unsigned long hval = 5381;
    for (const char *c = p; *c; c++) hval = ((hval << 5) + hval) ^ (unsigned char)*c;

    const char *home = getenv("HOME");
    const char *xdg_cache = getenv("XDG_CACHE_HOME");
    char cdir[PATH_MAX - 128];
    if (xdg_cache && xdg_cache[0]) snprintf(cdir, sizeof(cdir), "%s/wallpick", xdg_cache);
    else snprintf(cdir, sizeof(cdir), "%s/.cache/wallpick", home ? home : "/tmp");
    mkdir_p(cdir);

    snprintf(out, sz, "%s/bg-%lx-%lld-%lld-%dx%d.jpg",
             cdir, hval, (long long)st.st_mtime, (long long)st.st_size, pw, ph);
    return true;
}

/* Save pre-scaled ARGB32 (BGRX in memory) buffer to high-quality 4:4:4 JPEG (~9ms decode!) */
static bool save_bg_cache_jpeg(const char *dst_path, const uint32_t *argb, int pw, int ph) {
    char tmp[PATH_MAX + 32];
    int tn = snprintf(tmp, sizeof(tmp), "%.3900s.tmp.%d", dst_path, (int)getpid());
    if (tn <= 0 || (size_t)tn >= sizeof(tmp)) return false;

    FILE *fp = fopen(tmp, "wb");
    if (!fp) return false;

    struct jpeg_compress_struct cinfo;
    struct jpeg_error_mgr jerr;
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_compress(&cinfo);
    jpeg_stdio_dest(&cinfo, fp);

    cinfo.image_width = (JDIMENSION)pw;
    cinfo.image_height = (JDIMENSION)ph;
    cinfo.input_components = 4;
    cinfo.in_color_space = JCS_EXT_BGRX;
    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, 95, TRUE);
    /* 4:4:4 chroma so sharp art / UI lines stay razor crisp */
    cinfo.comp_info[0].h_samp_factor = 1;
    cinfo.comp_info[0].v_samp_factor = 1;

    jpeg_start_compress(&cinfo, TRUE);
    while (cinfo.next_scanline < cinfo.image_height) {
        JSAMPROW row = (JSAMPROW)((const unsigned char *)argb + (size_t)cinfo.next_scanline * (size_t)pw * 4u);
        jpeg_write_scanlines(&cinfo, &row, 1);
    }
    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);
    fclose(fp);

    if (rename(tmp, dst_path) != 0) { unlink(tmp); return false; }
    return true;
}

/* Decode exact-size cached JPEG straight into ARGB32 buffer in ~8-10 ms (zero scaling!) */
static bool load_bg_cache_exact(const char *cpath, uint32_t *dst_argb, int pw, int ph) {
    FILE *fp = fopen(cpath, "rb");
    if (!fp) return false;
    struct jpeg_decompress_struct cinfo;
    struct jpeg_error_mgr jerr;
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_decompress(&cinfo);
    jpeg_stdio_src(&cinfo, fp);
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK ||
        (int)cinfo.image_width != pw || (int)cinfo.image_height != ph) {
        jpeg_destroy_decompress(&cinfo);
        fclose(fp);
        return false;
    }
    cinfo.out_color_space = JCS_EXT_BGRX;
    jpeg_start_decompress(&cinfo);
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW row = (JSAMPROW)((unsigned char *)dst_argb + (size_t)cinfo.output_scanline * (size_t)pw * 4u);
        jpeg_read_scanlines(&cinfo, &row, 1);
    }
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    fclose(fp);
    size_t npx = (size_t)pw * (size_t)ph;
    for (size_t i = 0; i < npx; i++) dst_argb[i] |= 0xFF000000u;
    return true;
}

/* Pre-scale and cache one wallpaper to pw x ph (used both lazily and by --warm) */
static bool ensure_bg_cached(const char *src_path, int pw, int ph, uint32_t *opt_out_argb, char *out_cpath, size_t csz) {
    char cpath[PATH_MAX];
    if (!bg_cache_path(src_path, pw, ph, cpath, sizeof(cpath))) return false;
    if (out_cpath && csz > 0) snprintf(out_cpath, csz, "%s", cpath);

    if (opt_out_argb) {
        if (load_bg_cache_exact(cpath, opt_out_argb, pw, ph)) return true;
    } else if (access(cpath, R_OK) == 0) {
        return true;
    }

    cairo_surface_t *img = load_image_full(src_path, pw, ph);
    if (!img) return false;
    uint32_t *buf = opt_out_argb ? opt_out_argb : malloc((size_t)pw * (size_t)ph * 4u);
    if (!buf) { cairo_surface_destroy(img); return false; }

    cairo_surface_t *tmp = cairo_image_surface_create_for_data(
        (unsigned char *)buf, CAIRO_FORMAT_ARGB32, pw, ph, pw * 4);
    cairo_t *cr = cairo_create(tmp);
    int sw = cairo_image_surface_get_width(img);
    int sh = cairo_image_surface_get_height(img);
    double sc = fmax((double)pw / (double)sw, (double)ph / (double)sh);
    double dw = sw * sc, dh = sh * sc;
    cairo_translate(cr, (pw - dw) * 0.5, (ph - dh) * 0.5);
    cairo_scale(cr, sc, sc);
    cairo_set_source_surface(cr, img, 0.0, 0.0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(tmp);
    cairo_surface_destroy(img);

    size_t npx = (size_t)pw * (size_t)ph;
    for (size_t i = 0; i < npx; i++) buf[i] |= 0xFF000000u;

    save_bg_cache_jpeg(cpath, buf, pw, ph);
    if (!opt_out_argb) free(buf);
    return true;
}

typedef struct {
    struct wl_buffer *wl_buf;
    uint32_t *data;
    size_t size;
    int w, h;
    bool busy;
    double r_painted;
} TransBuf;

typedef struct TransApp TransApp;
typedef struct {
    TransApp *app;
    struct wl_output *wl_out;
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surf;
    struct wp_viewport *viewport;
    struct wp_fractional_scale_v1 *frac_scale;
    struct wl_callback *frame_cb;
    TransBuf bufs[2];
    uint32_t *src_argb;
    int lw, lh, pw, ph;
    uint32_t scale_num;
    double cx, cy, r_max;
    bool configured;
    bool finished;
} TransOut;

struct TransApp {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct wp_viewporter *viewporter;
    struct wp_fractional_scale_manager_v1 *frac_mgr;

    const char *wall_path;
    char cached_bg[PATH_MAX];
    bool load_failed;
    double ox_norm, oy_norm;
    double t_start_ms;
    bool started;
    bool all_done;

    TransOut outs[8];
    int nouts;
};

static void trans_buf_rel(void *d, struct wl_buffer *b) { (void)b; ((TransBuf *)d)->busy = false; }
static const struct wl_buffer_listener trans_buf_ls = { .release = trans_buf_rel };

static void trans_buf_free(TransBuf *b) {
    if (b->wl_buf) wl_buffer_destroy(b->wl_buf);
    if (b->data && b->data != MAP_FAILED) munmap(b->data, b->size);
    memset(b, 0, sizeof(*b));
    b->r_painted = -4.0;
}

static bool trans_buf_init(TransApp *a, TransBuf *b, int pw, int ph) {
    trans_buf_free(b);
    size_t sz = (size_t)pw * (size_t)ph * 4u;
    int fd = memfd_create("walltrans-shm", MFD_CLOEXEC);
    if (fd < 0) return false;
    if (ftruncate(fd, (off_t)sz) < 0) { close(fd); return false; }
    void *mem = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) { close(fd); return false; }
    memset(mem, 0, sz); /* fully transparent = shows old swaybg underneath */
    struct wl_shm_pool *pool = wl_shm_create_pool(a->shm, fd, (int32_t)sz);
    b->wl_buf = wl_shm_pool_create_buffer(pool, 0, pw, ph, pw * 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_buffer_add_listener(b->wl_buf, &trans_buf_ls, b);
    b->data = (uint32_t *)mem;
    b->size = sz;
    b->w = pw; b->h = ph;
    b->busy = false;
    b->r_painted = -4.0;
    return true;
}

static inline uint32_t premul_px(uint32_t argb, uint32_t a) {
    uint32_t r = ((argb >> 16) & 0xFFu);
    uint32_t g = ((argb >> 8) & 0xFFu);
    uint32_t bl = (argb & 0xFFu);
    r = (r * a + 127u) / 255u;
    g = (g * a + 127u) / 255u;
    bl = (bl * a + 127u) / 255u;
    return (a << 24) | (r << 16) | (g << 8) | bl;
}

/* Incremental anti-aliased ring blit: writes each screen pixel at most once (<0.4 ms/frame) */
static void blit_circle_ring(uint32_t *dst, const uint32_t *src, int pw, int ph,
                             double cx, double cy, double r_old, double r_new) {
    double ro = r_new + 1.0;
    double ri = r_new > 1.5 ? (r_new - 1.5) : 0.0;
    double rp = r_old > 2.0 ? (r_old - 2.0) : 0.0;

    int y0 = (int)floor(cy - ro);
    int y1 = (int)ceil(cy + ro);
    if (y0 < 0) y0 = 0;
    if (y1 >= ph) y1 = ph - 1;

    double ro2 = ro * ro, ri2 = ri * ri, rp2 = rp * rp;
    for (int y = y0; y <= y1; y++) {
        double dy = ((double)y + 0.5) - cy;
        double dy2 = dy * dy;
        if (dy2 >= ro2) continue;

        double dx_o = sqrt(ro2 - dy2);
        int xo0 = (int)floor(cx - dx_o);
        int xo1 = (int)ceil(cx + dx_o);
        if (xo0 < 0) xo0 = 0;
        if (xo1 >= pw) xo1 = pw - 1;

        uint32_t *drow = dst + (size_t)y * (size_t)pw;
        const uint32_t *srow = src + (size_t)y * (size_t)pw;

        int xi0 = xo1 + 1, xi1 = xo0 - 1;
        if (ri > 0.0 && dy2 < ri2) {
            double dx_i = sqrt(ri2 - dy2);
            xi0 = (int)ceil(cx - dx_i);
            xi1 = (int)floor(cx + dx_i);
            if (xi0 < xo0) xi0 = xo0;
            if (xi1 > xo1) xi1 = xo1;
        }

        if (xi0 <= xi1) {
            /* Left anti-aliased rim */
            for (int x = xo0; x < xi0; x++) {
                double dx = ((double)x + 0.5) - cx;
                double dist = sqrt(dx * dx + dy2);
                double af = r_new + 0.5 - dist;
                if (af <= 0.0) continue;
                if (af >= 1.0) drow[x] = srow[x];
                else drow[x] = premul_px(srow[x], (uint32_t)(af * 255.0 + 0.5));
            }
            /* Interior newly-opaque spans via raw memcpy (skipping already-opaque [xp0..xp1]) */
            if (rp > 0.0 && dy2 < rp2) {
                double dx_p = sqrt(rp2 - dy2);
                int xp0 = (int)ceil(cx - dx_p);
                int xp1 = (int)floor(cx + dx_p);
                if (xp0 < xi0) xp0 = xi0;
                if (xp1 > xi1) xp1 = xi1;
                if (xp0 > xi0) memcpy(drow + xi0, srow + xi0, (size_t)(xp0 - xi0) * 4u);
                if (xi1 > xp1) memcpy(drow + xp1 + 1, srow + xp1 + 1, (size_t)(xi1 - xp1) * 4u);
            } else {
                memcpy(drow + xi0, srow + xi0, (size_t)(xi1 - xi0 + 1) * 4u);
            }
            /* Right anti-aliased rim */
            for (int x = xi1 + 1; x <= xo1; x++) {
                double dx = ((double)x + 0.5) - cx;
                double dist = sqrt(dx * dx + dy2);
                double af = r_new + 0.5 - dist;
                if (af <= 0.0) continue;
                if (af >= 1.0) drow[x] = srow[x];
                else drow[x] = premul_px(srow[x], (uint32_t)(af * 255.0 + 0.5));
            }
        } else {
            /* Top/bottom cap: pure anti-aliased pixels */
            for (int x = xo0; x <= xo1; x++) {
                double dx = ((double)x + 0.5) - cx;
                double dist = sqrt(dx * dx + dy2);
                double af = r_new + 0.5 - dist;
                if (af <= 0.0) continue;
                if (af >= 1.0) drow[x] = srow[x];
                else drow[x] = premul_px(srow[x], (uint32_t)(af * 255.0 + 0.5));
            }
        }
    }
}

static void trans_prepare_out(TransOut *o) {
    TransApp *a = o->app;
    uint32_t snum = o->scale_num > 0 ? o->scale_num : 120;
    int pw = o->viewport ? (int)((o->lw * (int)snum + 60) / 120) : o->lw;
    int ph = o->viewport ? (int)((o->lh * (int)snum + 60) / 120) : o->lh;
    if (pw <= 0 || ph <= 0) return;
    if (o->src_argb && o->pw == pw && o->ph == ph) return;

    free(o->src_argb);
    o->pw = pw; o->ph = ph;
    o->src_argb = malloc((size_t)pw * (size_t)ph * 4u);
    if (!o->src_argb) { a->load_failed = true; g_trans_stop = 1; return; }

    char cpath[PATH_MAX] = {0};
    if (!ensure_bg_cached(a->wall_path, pw, ph, o->src_argb, cpath, sizeof(cpath))) {
        free(o->src_argb); o->src_argb = NULL;
        a->load_failed = true;
        g_trans_stop = 1;
        return;
    }
    if (!a->cached_bg[0] && cpath[0] && access(cpath, R_OK) == 0) {
        snprintf(a->cached_bg, sizeof(a->cached_bg), "%s", cpath);
    }

    trans_buf_init(a, &o->bufs[0], pw, ph);
    trans_buf_init(a, &o->bufs[1], pw, ph);

    o->cx = a->ox_norm * (double)pw;
    o->cy = a->oy_norm * (double)ph;
    double mx = fmax(o->cx, (double)pw - o->cx);
    double my = fmax(o->cy, (double)ph - o->cy);
    o->r_max = hypot(mx, my) + 4.0;
}

static void trans_render_step(TransOut *o);

static void trans_frame_done(void *d, struct wl_callback *cb, uint32_t t) {
    (void)t;
    TransOut *o = (TransOut *)d;
    if (cb) wl_callback_destroy(cb);
    o->frame_cb = NULL;
    if (!g_trans_stop && !o->finished) trans_render_step(o);
}
static const struct wl_callback_listener trans_frame_ls = { .done = trans_frame_done };

static void trans_render_step(TransOut *o) {
    TransApp *a = o->app;
    if (!o->configured || !o->src_argb) return;
    if (!a->started) { a->started = true; a->t_start_ms = wl_now_ms(); }

    TransBuf *b = !o->bufs[0].busy ? &o->bufs[0]
                : !o->bufs[1].busy ? &o->bufs[1]
                : &o->bufs[0];
    if (!b->wl_buf) return;

    double elapsed = wl_now_ms() - a->t_start_ms;
    double u = elapsed / 560.0;
    if (u < 0.0) u = 0.0;
    if (u > 1.0) u = 1.0;

    if (u >= 1.0) {
        memcpy(b->data, o->src_argb, (size_t)o->pw * (size_t)o->ph * 4u);
        b->r_painted = o->r_max + 8.0;
        o->finished = true;
    } else {
        double eased = 1.0 - pow(1.0 - u, 2.7);
        double r = 12.0 + eased * (o->r_max - 12.0);
        blit_circle_ring(b->data, o->src_argb, o->pw, o->ph, o->cx, o->cy, b->r_painted, r);
        b->r_painted = r;
    }

    if (o->viewport) wp_viewport_set_destination(o->viewport, o->lw, o->lh);
    wl_surface_attach(o->surface, b->wl_buf, 0, 0);
    wl_surface_damage_buffer(o->surface, 0, 0, o->pw, o->ph);
    b->busy = true;
    if (!o->finished) {
        o->frame_cb = wl_surface_frame(o->surface);
        wl_callback_add_listener(o->frame_cb, &trans_frame_ls, o);
    }
    wl_surface_commit(o->surface);

    bool done = true;
    for (int i = 0; i < a->nouts; i++) {
        if (!a->outs[i].finished) { done = false; break; }
    }
    if (done) a->all_done = true;
}

static void trans_frac_pref(void *d, struct wp_fractional_scale_v1 *fs, uint32_t sc) {
    (void)fs;
    TransOut *o = (TransOut *)d;
    if (sc > 0 && sc != o->scale_num) {
        o->scale_num = sc;
        if (o->configured && o->src_argb && !o->finished) trans_prepare_out(o);
    }
}
static const struct wp_fractional_scale_v1_listener trans_frac_ls = { .preferred_scale = trans_frac_pref };

static void trans_layer_cfg(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t ser, uint32_t w, uint32_t h) {
    TransOut *o = (TransOut *)d;
    zwlr_layer_surface_v1_ack_configure(ls, ser);
    o->lw = (int)w; o->lh = (int)h;
    o->configured = true;
}
static void trans_layer_closed(void *d, struct zwlr_layer_surface_v1 *ls) {
    (void)ls; ((TransOut *)d)->app->all_done = true; g_trans_stop = 1;
}
static const struct zwlr_layer_surface_v1_listener trans_layer_ls = {
    .configure = trans_layer_cfg, .closed = trans_layer_closed
};

static void trans_reg_global(void *d, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
    TransApp *a = (TransApp *)d;
    if (strcmp(iface, wl_compositor_interface.name) == 0)
        a->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    else if (strcmp(iface, wl_shm_interface.name) == 0)
        a->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0)
        a->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4);
    else if (strcmp(iface, wp_viewporter_interface.name) == 0)
        a->viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    else if (strcmp(iface, wp_fractional_scale_manager_v1_interface.name) == 0)
        a->frac_mgr = wl_registry_bind(reg, name, &wp_fractional_scale_manager_v1_interface, 1);
    else if (strcmp(iface, wl_output_interface.name) == 0 && a->nouts < 8) {
        TransOut *o = &a->outs[a->nouts++];
        memset(o, 0, sizeof(*o));
        o->app = a;
        o->scale_num = 120;
        o->bufs[0].r_painted = o->bufs[1].r_painted = -4.0;
        o->wl_out = wl_registry_bind(reg, name, &wl_output_interface, ver < 3 ? ver : 3);
    }
}
static void trans_reg_rem(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener trans_reg_ls = { .global = trans_reg_global, .global_remove = trans_reg_rem };

static void swap_swaybg_now(const char *path) {
    pid_t old_pids[32];
    size_t old_n = 0;
    collect_swaybg_pids(old_pids, 32, &old_n);

    pid_t p = fork();
    if (p == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        char *argv[] = {"swaybg", "-m", "fill", "-i", (char *)path, NULL};
        execvp("swaybg", argv);
        _exit(127);
    }
    struct timespec ts = { .tv_sec = 0, .tv_nsec = 220000000L };
    nanosleep(&ts, NULL);
    for (size_t i = 0; i < old_n; i++) kill(old_pids[i], SIGTERM);
    struct timespec ts2 = { .tv_sec = 0, .tv_nsec = 35000000L };
    nanosleep(&ts2, NULL);
}

static int run_wall_transition(const char *path, double ox_norm, double oy_norm) {
    if (ox_norm < 0.0) ox_norm = 0.0;
    if (ox_norm > 1.0) ox_norm = 1.0;
    if (oy_norm < 0.0) oy_norm = 0.0;
    if (oy_norm > 1.0) oy_norm = 1.0;

    /* Cancel any earlier in-flight transition cleanly */
    const char *rt = getenv("XDG_RUNTIME_DIR");
    char pidf[PATH_MAX];
    snprintf(pidf, sizeof(pidf), "%s/wallpick-trans.pid", (rt && rt[0]) ? rt : "/tmp");
    FILE *rf = fopen(pidf, "r");
    if (rf) {
        long opid = 0;
        if (fscanf(rf, "%ld", &opid) == 1 && opid > 1 && opid != (long)getpid()) {
            kill((pid_t)opid, SIGTERM);
        }
        fclose(rf);
    }
    char pidtmp[PATH_MAX + 32];
    snprintf(pidtmp, sizeof(pidtmp), "%s.tmp.%d", pidf, (int)getpid());
    FILE *wf = fopen(pidtmp, "w");
    if (wf) {
        fprintf(wf, "%d\n", (int)getpid());
        fclose(wf);
        rename(pidtmp, pidf);
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = trans_sig_handler;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    TransApp a;
    memset(&a, 0, sizeof(a));
    a.wall_path = path;
    a.ox_norm = ox_norm;
    a.oy_norm = oy_norm;

    a.display = wl_display_connect(NULL);
    if (!a.display) { swap_swaybg_now(path); return 0; }
    a.registry = wl_display_get_registry(a.display);
    wl_registry_add_listener(a.registry, &trans_reg_ls, &a);
    wl_display_roundtrip(a.display);
    wl_display_roundtrip(a.display);

    if (!a.compositor || !a.shm || !a.layer_shell || a.nouts == 0) {
        wl_display_disconnect(a.display);
        swap_swaybg_now(path);
        return 0;
    }

    /* Empty input region so desktop stays 100% interactive during the 560ms circle reveal */
    struct wl_region *empty = wl_compositor_create_region(a.compositor);

    for (int i = 0; i < a.nouts; i++) {
        TransOut *o = &a.outs[i];
        o->surface = wl_compositor_create_surface(a.compositor);
        wl_surface_set_input_region(o->surface, empty);
        if (a.viewporter) o->viewport = wp_viewporter_get_viewport(a.viewporter, o->surface);
        if (a.frac_mgr) {
            o->frac_scale = wp_fractional_scale_manager_v1_get_fractional_scale(a.frac_mgr, o->surface);
            wp_fractional_scale_v1_add_listener(o->frac_scale, &trans_frac_ls, o);
        }
        /* LAYER_BOTTOM sits strictly ABOVE swaybg (BACKGROUND) and BELOW every window & Waybar */
        o->layer_surf = zwlr_layer_shell_v1_get_layer_surface(
            a.layer_shell, o->surface, o->wl_out, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, "walltrans");
        zwlr_layer_surface_v1_set_anchor(o->layer_surf,
            ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
            ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_exclusive_zone(o->layer_surf, -1);
        zwlr_layer_surface_v1_set_keyboard_interactivity(o->layer_surf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
        zwlr_layer_surface_v1_add_listener(o->layer_surf, &trans_layer_ls, o);
        wl_surface_commit(o->surface);
    }
    wl_region_destroy(empty);
    /* Dispatch initial configure + preferred_scale BEFORE decoding so we hit exact physical pw x ph cache once */
    wl_display_roundtrip(a.display);
    for (int i = 0; i < a.nouts; i++) {
        if (a.outs[i].configured) {
            trans_prepare_out(&a.outs[i]);
            if (!g_trans_stop) trans_render_step(&a.outs[i]);
        }
    }
    wl_display_flush(a.display);

    int wl_fd = wl_display_get_fd(a.display);
    while (!a.all_done && !g_trans_stop) {
        while (wl_display_prepare_read(a.display) != 0) wl_display_dispatch_pending(a.display);
        if (wl_display_flush(a.display) < 0 && errno != EAGAIN) { wl_display_cancel_read(a.display); break; }
        struct pollfd pfd = { .fd = wl_fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 100);
        if (pr > 0 && (pfd.revents & POLLIN)) {
            if (wl_display_read_events(a.display) < 0) break;
            wl_display_dispatch_pending(a.display);
        } else {
            wl_display_cancel_read(a.display);
        }
    }

    if (!g_trans_stop) {
        wl_display_roundtrip(a.display);
        /* Hand off to swaybg using the exact-resolution cached JPEG (~12ms decode -> zero flick!) */
        swap_swaybg_now(a.cached_bg[0] ? a.cached_bg : path);
    } else if (a.load_failed) {
        swap_swaybg_now(path);
    }

    for (int i = 0; i < a.nouts; i++) {
        TransOut *o = &a.outs[i];
        if (o->frame_cb) wl_callback_destroy(o->frame_cb);
        trans_buf_free(&o->bufs[0]);
        trans_buf_free(&o->bufs[1]);
        free(o->src_argb);
        if (o->layer_surf) zwlr_layer_surface_v1_destroy(o->layer_surf);
        if (o->frac_scale) wp_fractional_scale_v1_destroy(o->frac_scale);
        if (o->viewport) wp_viewport_destroy(o->viewport);
        if (o->surface) wl_surface_destroy(o->surface);
        if (o->wl_out) wl_output_destroy(o->wl_out);
    }
    wl_display_roundtrip(a.display);
    wl_display_disconnect(a.display);

    FILE *cf = fopen(pidf, "r");
    if (cf) {
        long cur = 0;
        if (fscanf(cf, "%ld", &cur) == 1 && cur == (long)getpid()) { fclose(cf); unlink(pidf); }
        else fclose(cf);
    }
    return 0;
}

static void update_state_link(const char *state_link, const char *path) {
    char tmp_link[PATH_MAX + 32];
    int ln = snprintf(tmp_link, sizeof(tmp_link), "%s.tmp.%d", state_link, (int)getpid());
    if (ln > 0 && (size_t)ln < sizeof(tmp_link)) {
        unlink(tmp_link);
        if (symlink(path, tmp_link) == 0) rename(tmp_link, state_link);
    }
}

static void query_live_cursor_norm(double *ox, double *oy) {
    *ox = 0.5;
    *oy = 0.5;
    char sock_path[PATH_MAX] = {0};
    const char *env_sock = getenv("MANGO_INSTANCE_SIGNATURE");
    if (env_sock && env_sock[0]) {
        snprintf(sock_path, sizeof(sock_path), "%s", env_sock);
    } else {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (!rt || !rt[0]) return;
        DIR *d = opendir(rt);
        if (!d) return;
        struct dirent *e;
        while ((e = readdir(d))) {
            if (strncmp(e->d_name, "mango-", 6) == 0 && strstr(e->d_name, ".sock")) {
                snprintf(sock_path, sizeof(sock_path), "%s/%s", rt, e->d_name);
                break;
            }
        }
        closedir(d);
    }
    if (!sock_path[0]) return;

    char reply[1024];
    if (!wl_mango_ipc_cmd(sock_path, "get cursorpos\n", reply, sizeof(reply))) return;
    double cx = 0.0, cy = 0.0;
    if (!wl_json_get_num(reply, "x", &cx) || !wl_json_get_num(reply, "y", &cy)) return;

    char mon[64] = {0};
    double mx = 0.0, my = 0.0, mw = 0.0, mh = 0.0;
    if (wl_json_get_str(reply, "monitor", mon, sizeof(mon))) {
        char mcmd[96], mrep[2048];
        snprintf(mcmd, sizeof(mcmd), "get monitor %s\n", mon);
        if (wl_mango_ipc_cmd(sock_path, mcmd, mrep, sizeof(mrep))) {
            wl_json_get_num(mrep, "x", &mx);
            wl_json_get_num(mrep, "y", &my);
            wl_json_get_num(mrep, "width", &mw);
            wl_json_get_num(mrep, "height", &mh);
        }
    }
    if (mw > 1.0 && mh > 1.0) {
        *ox = fmax(0.0, fmin(1.0, (cx - mx) / mw));
        *oy = fmax(0.0, fmin(1.0, (cy - my) / mh));
    }
}

static void apply_wallpaper(WlCard *card, WallState *s, size_t idx, double ox_norm, double oy_norm) {
    (void)card;
    if (idx >= s->count) return;
    const char *path = s->items[idx].path;
    for (size_t i = 0; i < s->count; i++) s->items[i].is_current = (i == idx);

    update_state_link(s->state_link, path);

    char ox_s[32], oy_s[32];
    snprintf(ox_s, sizeof(ox_s), "%.4f", ox_norm);
    snprintf(oy_s, sizeof(oy_s), "%.4f", oy_norm);

    pid_t p1 = fork();
    if (p1 == 0) {
        setsid();
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO); dup2(devnull, STDOUT_FILENO); dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        pid_t p2 = fork();
        if (p2 == 0) {
            char *argv[] = {"wallpick", "--transition", (char *)path, ox_s, oy_s, NULL};
            execv("/proc/self/exe", argv);
            char *fb[] = {"swaybg", "-m", "fill", "-i", (char *)path, NULL};
            execvp("swaybg", fb);
            _exit(127);
        }
        _exit(0);
    } else if (p1 > 0) {
        waitpid(p1, NULL, 0);
    }
}

static void cell_origin_norm(const WlCard *card, const WallState *s, int fidx, double *ox, double *oy) {
    *ox = 0.5; *oy = 0.5;
    if (!card || card->logical_w <= 0 || card->logical_h <= 0 || fidx < 0) return;
    int col = fidx % COLS;
    int row = fidx / COLS;
    double cx = card->card_x + s->grid_x + col * (CELL_W + GAP) + CELL_W * 0.5;
    double cy = card->card_y + s->grid_y + row * (CELL_H + GAP) - s->scroll_y + CELL_H * 0.5;
    *ox = fmax(0.0, fmin(1.0, cx / (double)card->logical_w));
    *oy = fmax(0.0, fmin(1.0, cy / (double)card->logical_h));
}

static void update_metrics(WlCard *card, WallState *s) {
    size_t all_rows = (s->count + COLS - 1) / COLS;
    if (all_rows == 0) all_rows = 1;
    size_t box_rows = all_rows < VIS_ROWS ? all_rows : VIS_ROWS;
    size_t frows = (s->fcount + COLS - 1) / COLS;
    if (frows == 0) frows = 1;

    s->grid_x = PAD_X;
    s->grid_y = PAD_TOP + HEADER_H;
    s->grid_w = COLS * CELL_W + (COLS - 1) * GAP;
    s->grid_h = box_rows * CELL_H + (box_rows - 1) * GAP;

    double cw = s->grid_w + 2.0 * PAD_X;
    double ch = PAD_TOP + HEADER_H + s->grid_h + PAD_BOT;
    if (card->card_w != cw || card->card_h != ch) {
        wl_card_set_size(card, cw, ch);
    }

    double content_h = frows * CELL_H + (frows > 0 ? (frows - 1) * GAP : 0.0);
    s->max_scroll = content_h > s->grid_h ? content_h - s->grid_h : 0.0;
    if (s->scroll_y > s->max_scroll) s->scroll_y = s->max_scroll;
    if (s->scroll_y < 0.0) s->scroll_y = 0.0;
}

static void ensure_visible(WallState *s) {
    if (s->fcount == 0 || s->selected < 0) return;
    int row = s->selected / COLS;
    double y0 = row * (CELL_H + GAP), y1 = y0 + CELL_H;
    if (y0 < s->scroll_y) s->scroll_y = y0;
    else if (y1 > s->scroll_y + s->grid_h) s->scroll_y = y1 - s->grid_h;
    if (s->scroll_y < 0.0) s->scroll_y = 0.0;
    if (s->scroll_y > s->max_scroll) s->scroll_y = s->max_scroll;
}

static void rebuild_filter(WlCard *card, WallState *s, bool select_current) {
    s->fcount = 0;
    int cur_pos = -1;
    for (size_t i = 0; i < s->count; i++) {
        if (contains_icase(s->items[i].name, s->filter)) {
            if (s->items[i].is_current) cur_pos = (int)s->fcount;
            s->filtered[s->fcount++] = i;
        }
    }
    if (s->fcount == 0) s->selected = -1;
    else if (select_current && cur_pos >= 0) s->selected = cur_pos;
    else if (s->selected < 0 || (size_t)s->selected >= s->fcount) s->selected = 0;
    s->hovered = -1;
    s->scroll_y = 0.0;
    update_metrics(card, s);
    ensure_visible(s);
}

static int hit_cell(WallState *s, double cx, double cy) {
    if (cx < s->grid_x || cx > s->grid_x + s->grid_w ||
        cy < s->grid_y || cy > s->grid_y + s->grid_h) return -1;
    double rx = cx - s->grid_x;
    double ry = cy - s->grid_y + s->scroll_y;
    int col = (int)floor(rx / (CELL_W + GAP));
    int row = (int)floor(ry / (CELL_H + GAP));
    if (col < 0 || col >= COLS || row < 0) return -1;
    if (rx - col * (CELL_W + GAP) > CELL_W || ry - row * (CELL_H + GAP) > CELL_H) return -1;
    int idx = row * COLS + col;
    return (idx >= 0 && (size_t)idx < s->fcount) ? idx : -1;
}

static void cb_before_loop(WlCard *card, void *ud) {
    WallState *s = (WallState *)ud;
    scan_wallpapers(s);
    load_all_thumbs(s);
    rebuild_filter(card, s, true);
}

static void cb_draw(WlCard *card, cairo_t *cr, void *ud) {
    WallState *s = (WallState *)ud;
    const WlTheme *t = &card->theme;

    if (!s->initial_scroll_done) {
        s->initial_scroll_done = true;
        update_metrics(card, s);
        ensure_visible(s);
    }

    double hy = PAD_TOP + (HEADER_H - 10.0) * 0.5;
    wl_draw_icon(card, cr, "❯", s->grid_x + 6.0, hy, 13.0, true, t->accent);

    if (s->filter_len > 0) {
        double adv = wl_draw_text(card, cr, s->filter, s->grid_x + 18.0, hy, 13.0, true, t->fg_bright, WL_ALIGN_LEFT);
        /* Crisp typing caret */
        wl_set_color(cr, t->accent);
        cairo_rectangle(cr, floor(s->grid_x + 18.0 + adv + 2.0), floor(hy - 7.0), 1.5, 14.0);
        cairo_fill(cr);
    } else {
        int ai = s->hovered >= 0 ? s->hovered : s->selected;
        const char *lbl = (ai >= 0 && (size_t)ai < s->fcount) ? s->items[s->filtered[ai]].name : "Wallpapers";
        wl_draw_text_ellipsis(card, cr, lbl, s->grid_x + 18.0, hy, s->grid_w - 90.0, 12.5, true, t->fg_bright);
    }

    char count[32];
    snprintf(count, sizeof(count), "%zu/%zu", s->fcount, s->count);
    wl_draw_text(card, cr, count, s->grid_x + s->grid_w - 2.0, hy, 11.5, false, t->muted, WL_ALIGN_RIGHT);
    wl_draw_divider(card, cr, 0, s->grid_y - 8.0, 0);

    cairo_save(cr);
    cairo_rectangle(cr, s->grid_x - 3.0, s->grid_y - 3.0, s->grid_w + 6.0, s->grid_h + 6.0);
    cairo_clip(cr);

    if (s->fcount == 0) {
        wl_draw_text(card, cr, "no matches", s->grid_x + s->grid_w * 0.5,
                     s->grid_y + s->grid_h * 0.5, 13.0, false, t->muted, WL_ALIGN_CENTER);
    }

    for (size_t i = 0; i < s->fcount; i++) {
        int col = (int)(i % COLS), row = (int)(i / COLS);
        double x = s->grid_x + col * (CELL_W + GAP);
        double y = s->grid_y + row * (CELL_H + GAP) - s->scroll_y;
        if (y + CELL_H < s->grid_y - 4.0 || y > s->grid_y + s->grid_h + 4.0) continue;

        WallItem *it = &s->items[s->filtered[i]];
        int active_hi = (s->hovered >= 0) ? s->hovered : s->selected;
        bool hi = ((int)i == active_hi);

        cairo_save(cr);
        wl_rounded_rect(cr, x, y, CELL_W, CELL_H, t->inner_radius);
        cairo_clip(cr);

        if (it->surf) {
            cairo_save(cr);
            cairo_translate(cr, x, y);
            cairo_scale(cr, CELL_W / (double)it->surf_w, CELL_H / (double)it->surf_h);
            cairo_set_source_surface(cr, it->surf, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
            cairo_paint(cr);
            cairo_restore(cr);
        } else {
            wl_set_color(cr, t->surface);
            cairo_paint(cr);
        }

        if (!hi) {
            WlColor dim = t->bg; dim.a = 0.14;
            wl_set_color(cr, dim);
            cairo_paint(cr);
        }

        if (it->is_current) {
            double bx = x + CELL_W - 14.0, by = y + 14.0;
            WlColor ring = t->bg; ring.a = 0.92;
            cairo_new_sub_path(cr);
            cairo_arc(cr, bx, by, 6.0, 0, 2.0 * M_PI);
            wl_set_color(cr, ring);
            cairo_fill(cr);
            cairo_new_sub_path(cr);
            cairo_arc(cr, bx, by, 3.2, 0, 2.0 * M_PI);
            wl_set_color(cr, t->fg_bright);
            cairo_fill(cr);
        }
        cairo_restore(cr);

        wl_rounded_rect(cr, x + 0.5, y + 0.5, CELL_W - 1.0, CELL_H - 1.0, t->inner_radius);
        wl_set_color(cr, hi ? t->accent : t->border);
        cairo_set_line_width(cr, hi ? 2.0 : 1.0);
        cairo_stroke(cr);
    }

    cairo_restore(cr);
    wl_draw_scrollbar(card, cr, card->card_w - 8.0, s->grid_y, s->grid_h, s->scroll_y, s->max_scroll);
}

static bool cb_motion(WlCard *card, double cx, double cy, void *ud) {
    WallState *s = (WallState *)ud;
    int hit = hit_cell(s, cx, cy);
    if (hit != s->hovered) {
        s->hovered = hit;
        if (hit >= 0) s->selected = hit;
        wl_card_redraw(card);
    }
    return hit >= 0;
}

static void cb_click(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    WallState *s = (WallState *)ud;
    int hit = hit_cell(s, cx, cy);
    if (hit >= 0 && (size_t)hit < s->fcount) {
        s->selected = hit;
        double ox = (card->logical_w > 0) ? (card->pointer_x / (double)card->logical_w) : 0.5;
        double oy = (card->logical_h > 0) ? (card->pointer_y / (double)card->logical_h) : 0.5;
        apply_wallpaper(card, s, s->filtered[hit], ox, oy);
        if (btn == BTN_LEFT) wl_card_quit(card);
        else wl_card_redraw(card);
    }
}

static void cb_scroll(WlCard *card, double cx, double cy, double dy, void *ud) {
    WallState *s = (WallState *)ud;
    s->scroll_y += dy * 3.2;
    if (s->scroll_y < 0.0) s->scroll_y = 0.0;
    if (s->scroll_y > s->max_scroll) s->scroll_y = s->max_scroll;
    s->hovered = hit_cell(s, cx, cy);
    wl_card_redraw(card);
}

static void cb_key(WlCard *card, xkb_keysym_t sym, const char *utf8, bool ctrl, bool shift, void *ud) {
    WallState *s = (WallState *)ud;
    switch (sym) {
        case XKB_KEY_Escape:
            if (s->filter_len > 0) {
                s->filter[0] = '\0'; s->filter_len = 0;
                rebuild_filter(card, s, true);
                wl_card_redraw(card);
            } else {
                wl_card_quit(card);
            }
            return;
        case XKB_KEY_Return:
        case XKB_KEY_KP_Enter:
            if (s->selected >= 0 && (size_t)s->selected < s->fcount) {
                double ox, oy;
                cell_origin_norm(card, s, s->selected, &ox, &oy);
                apply_wallpaper(card, s, s->filtered[s->selected], ox, oy);
                if (!shift) wl_card_quit(card);
                else wl_card_redraw(card);
            }
            return;
        case XKB_KEY_Left:
        case XKB_KEY_ISO_Left_Tab:
            if (s->fcount > 0 && s->selected > 0) { s->selected--; s->hovered = -1; ensure_visible(s); wl_card_redraw(card); }
            return;
        case XKB_KEY_Right:
        case XKB_KEY_Tab:
            if (s->fcount > 0 && (size_t)(s->selected + 1) < s->fcount) { s->selected++; s->hovered = -1; ensure_visible(s); wl_card_redraw(card); }
            return;
        case XKB_KEY_Up:
            if (s->fcount > 0 && s->selected >= COLS) { s->selected -= COLS; s->hovered = -1; ensure_visible(s); wl_card_redraw(card); }
            return;
        case XKB_KEY_Down:
            if (s->fcount > 0 && (size_t)(s->selected + COLS) < s->fcount) { s->selected += COLS; s->hovered = -1; ensure_visible(s); wl_card_redraw(card); }
            return;
        case XKB_KEY_BackSpace:
            if (s->filter_len > 0) { s->filter[--s->filter_len] = '\0'; rebuild_filter(card, s, false); wl_card_redraw(card); }
            return;
        default: break;
    }

    if (ctrl && (sym == XKB_KEY_r || sym == XKB_KEY_R)) {
        if (s->fcount > 0) {
            srand((unsigned int)(time(NULL) ^ getpid()));
            size_t pick = (size_t)(rand() % (int)s->fcount);
            if (s->fcount > 1 && s->items[s->filtered[pick]].is_current) pick = (pick + 1) % s->fcount;
            s->selected = (int)pick;
            ensure_visible(s);
            double ox, oy;
            cell_origin_norm(card, s, s->selected, &ox, &oy);
            apply_wallpaper(card, s, s->filtered[pick], ox, oy);
            if (!shift) wl_card_quit(card);
            else wl_card_redraw(card);
        }
        return;
    }

    if (!ctrl && utf8[0] && utf8[1] == '\0' && (unsigned char)utf8[0] >= 0x20 &&
        (unsigned char)utf8[0] <= 0x7e && s->filter_len + 1 < sizeof(s->filter)) {
        s->filter[s->filter_len++] = utf8[0];
        s->filter[s->filter_len] = '\0';
        rebuild_filter(card, s, false);
        wl_card_redraw(card);
    }
}

int main(int argc, char **argv) {
    double t0 = wl_now_ms();
    bool warm_only = false, bench = false;
    int cycle_step = 0;
    const char *dir_arg = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--transition") == 0 && i + 1 < argc) {
            const char *tpath = argv[++i];
            double ox = (i + 1 < argc) ? atof(argv[++i]) : 0.5;
            double oy = (i + 1 < argc) ? atof(argv[++i]) : 0.5;
            return run_wall_transition(tpath, ox, oy);
        } else if (strcmp(argv[i], "--next") == 0) cycle_step = 1;
        else if (strcmp(argv[i], "--prev") == 0) cycle_step = -1;
        else if (strcmp(argv[i], "--warm") == 0) warm_only = true;
        else if (strcmp(argv[i], "--bench") == 0) bench = true;
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: wallpick [--next|--prev|--warm|--bench|--transition PATH OX OY] [WALLPAPER_DIR]\n"); return 0;
        } else dir_arg = argv[i];
    }

    WallState s;
    memset(&s, 0, sizeof(s));
    s.hovered = -1;

    const char *home = getenv("HOME"); if (!home) home = ".";
    const char *env_dir = getenv("WALLPAPER_DIR");
    if (dir_arg) snprintf(s.wall_dir, sizeof(s.wall_dir), "%s", dir_arg);
    else if (env_dir && env_dir[0]) snprintf(s.wall_dir, sizeof(s.wall_dir), "%s", env_dir);
    else snprintf(s.wall_dir, sizeof(s.wall_dir), "%s/Pictures/Wallpapers", home);

    const char *xdg_cache = getenv("XDG_CACHE_HOME");
    if (xdg_cache && xdg_cache[0]) snprintf(s.cache_dir, sizeof(s.cache_dir), "%s/wallpick", xdg_cache);
    else snprintf(s.cache_dir, sizeof(s.cache_dir), "%s/.cache/wallpick", home);
    mkdir_p(s.cache_dir);

    const char *xdg_state = getenv("XDG_STATE_HOME");
    char sdir[PATH_MAX - 32];
    if (xdg_state && xdg_state[0]) snprintf(sdir, sizeof(sdir), "%s", xdg_state);
    else snprintf(sdir, sizeof(sdir), "%s/.local/state", home);
    mkdir_p(sdir);
    snprintf(s.state_link, sizeof(s.state_link), "%s/current-wallpaper", sdir);
    if (!realpath(s.state_link, s.current_real)) s.current_real[0] = '\0';

    if (cycle_step != 0) {
        scan_wallpapers(&s);
        if (s.count > 0) {
            ssize_t cur = -1;
            for (size_t i = 0; i < s.count; i++) {
                if (s.items[i].is_current) { cur = (ssize_t)i; break; }
            }
            if (!(s.count == 1 && cur == 0)) {
                size_t idx;
                if (cur < 0) idx = (cycle_step > 0) ? 0 : (s.count - 1);
                else idx = (size_t)(((cur + (ssize_t)s.count + cycle_step) % (ssize_t)s.count));
                update_state_link(s.state_link, s.items[idx].path);
                double ox = 0.5, oy = 0.5;
                query_live_cursor_norm(&ox, &oy);
                run_wall_transition(s.items[idx].path, ox, oy);
            }
        }
    } else if (warm_only) {
        scan_wallpapers(&s);
        load_all_thumbs(&s);
        for (size_t i = 0; i < s.count; i++) {
            ensure_bg_cached(s.items[i].path, 1920, 1080, NULL, NULL, 0);
        }
    } else {
        WlCard card;
        memset(&card, 0, sizeof(card));
        card.app_name = "wallpick";
        card.mode_tag = "modal";
        card.anchor = WL_ANCHOR_CENTER;
        card.card_w = COLS * CELL_W + (COLS - 1) * GAP + 2.0 * PAD_X;
        card.card_h = PAD_TOP + HEADER_H + VIS_ROWS * CELL_H + (VIS_ROWS - 1) * GAP + PAD_BOT;
        card.bench_mode = bench;
        card.t_start_ms = t0;
        card.ud = &s;
        card.cb = (WlCardCallbacks){
            .on_before_loop = cb_before_loop,
            .on_draw = cb_draw,
            .on_motion = cb_motion,
            .on_click = cb_click,
            .on_scroll = cb_scroll,
            .on_key = cb_key,
        };
        wl_card_run(&card);
    }

    for (size_t i = 0; i < s.count; i++) {
        if (s.items[i].surf) cairo_surface_destroy(s.items[i].surf);
        free(s.items[i].path); free(s.items[i].name); free(s.items[i].fname); free(s.items[i].cache_path);
    }
    free(s.items);
    free(s.filtered);
    return 0;
}
