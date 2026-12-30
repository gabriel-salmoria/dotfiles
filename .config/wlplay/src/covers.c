#define _GNU_SOURCE
#include "covers.h"

#include <curl/curl.h>
#include <dirent.h>
#include <limits.h>
#include <malloc.h>
#include <png.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <turbojpeg.h>
#include <unistd.h>

#define MAX_LRU_SURFACES 128
#define MAX_LRU_BYTES    (12U * 1024U * 1024U)
#define MAX_PENDING_JOBS 48
#define MAX_DISK_BYTES   (32ULL * 1024ULL * 1024ULL)

typedef struct {
    char path[PATH_MAX];
    int tw;
    int th;
    size_t bytes;
    cairo_surface_t *surf;
    uint64_t lru_tick;
    bool failed;
} CacheEntry;

typedef struct CoverJob {
    char path[PATH_MAX];
    int tw;
    int th;
    uint8_t *bgra;
    bool ok;
    struct CoverJob *next;
} CoverJob;

struct CoverCache {
    char cache_dir[PATH_MAX - 64];
    int efd;
    pthread_t thr;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool stop;

    CoverJob *req_head, *req_tail;
    int req_count;
    char inflight_path[PATH_MAX];
    int inflight_tw;
    int inflight_th;
    CoverJob *done_head, *done_tail;

    CacheEntry lru[MAX_LRU_SURFACES];
    int lru_count;
    size_t lru_bytes;
    uint64_t tick;
};

static void safe_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool is_remote_url(const char *p) {
    return p && (strncmp(p, "https://", 8) == 0 || strncmp(p, "http://", 7) == 0);
}

static uint64_t fnv1a_64(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    while (s && *s) {
        h ^= (uint8_t)*s++;
        h *= 1099511628211ULL;
    }
    return h;
}

static void mkdir_p(const char *path) {
    char tmp[PATH_MAX];
    safe_copy(tmp, sizeof(tmp), path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0700);
}

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} RawBuf;

static size_t curl_raw_cb(void *ptr, size_t sz, size_t nm, void *ud) {
    size_t n = sz * nm;
    RawBuf *rb = ud;
    if (rb->len + n > 6U * 1024U * 1024U) return 0;
    if (rb->len + n > rb->cap) {
        size_t ncap = rb->cap ? rb->cap * 2 : 32768;
        while (ncap < rb->len + n) ncap *= 2;
        uint8_t *p = realloc(rb->data, ncap);
        if (!p) return 0;
        rb->data = p;
        rb->cap = ncap;
    }
    memcpy(rb->data + rb->len, ptr, n);
    rb->len += n;
    return n;
}

static uint8_t *load_file_bytes(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 16L * 1024L * 1024L) { fclose(f); return NULL; }
    rewind(f);
    uint8_t *buf = malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    size_t rn = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (rn != (size_t)sz) { free(buf); return NULL; }
    *out_len = rn;
    return buf;
}

typedef struct {
    char name[48];
    time_t mtime;
    uint64_t size;
} DiskEnt;

static int cmp_disk_ent(const void *a, const void *b) {
    const DiskEnt *da = a, *db = b;
    return (da->mtime < db->mtime) ? -1 : (da->mtime > db->mtime ? 1 : 0);
}

static void prune_disk_cache(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    DiskEnt *arr = NULL;
    size_t cnt = 0, cap = 0;
    uint64_t total = 0;
    struct dirent *de;
    char p[PATH_MAX];
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        snprintf(p, sizeof(p), "%s/%.40s", dir, de->d_name);
        struct stat st;
        if (stat(p, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (cnt == cap) {
            size_t ncap = cap ? cap * 2 : 128;
            DiskEnt *na = realloc(arr, ncap * sizeof(*arr));
            if (!na) break;
            arr = na;
            cap = ncap;
        }
        safe_copy(arr[cnt].name, sizeof(arr[cnt].name), de->d_name);
        arr[cnt].mtime = st.st_mtime;
        arr[cnt].size = (uint64_t)st.st_size;
        total += (uint64_t)st.st_size;
        cnt++;
    }
    closedir(d);

    if (total > MAX_DISK_BYTES && cnt > 0) {
        qsort(arr, cnt, sizeof(*arr), cmp_disk_ent);
        for (size_t i = 0; i < cnt && total > MAX_DISK_BYTES; i++) {
            snprintf(p, sizeof(p), "%s/%s", dir, arr[i].name);
            if (unlink(p) == 0) {
                total = (total >= arr[i].size) ? (total - arr[i].size) : 0;
            }
        }
    }
    free(arr);
}

static uint8_t *scale_cover_bgra(const uint8_t *src, int sw, int sh, int tw, int th) {
    if (!src || sw <= 0 || sh <= 0 || tw <= 0 || th <= 0) return NULL;
    uint8_t *dst = malloc((size_t)tw * (size_t)th * 4);
    if (!dst) return NULL;

    double src_ar = (double)sw / (double)sh;
    double dst_ar = (double)tw / (double)th;
    double crop_w = (double)sw, crop_h = (double)sh;
    double ox = 0.0, oy = 0.0;
    if (src_ar > dst_ar) {
        crop_w = (double)sh * dst_ar;
        ox = ((double)sw - crop_w) * 0.5;
    } else if (src_ar < dst_ar) {
        crop_h = (double)sw / dst_ar;
        oy = ((double)sh - crop_h) * 0.5;
    }

    if (crop_w >= (double)tw && crop_h >= (double)th) {
        for (int y = 0; y < th; y++) {
            int y0 = (int)(oy + (double)y * crop_h / (double)th);
            int y1 = (int)(oy + (double)(y + 1) * crop_h / (double)th);
            if (y0 < 0) y0 = 0;
            if (y1 <= y0) y1 = y0 + 1;
            if (y1 > sh) y1 = sh;
            for (int x = 0; x < tw; x++) {
                int x0 = (int)(ox + (double)x * crop_w / (double)tw);
                int x1 = (int)(ox + (double)(x + 1) * crop_w / (double)tw);
                if (x0 < 0) x0 = 0;
                if (x1 <= x0) x1 = x0 + 1;
                if (x1 > sw) x1 = sw;
                uint32_t b = 0, g = 0, r = 0, a = 0, cnt = 0;
                for (int sy = y0; sy < y1; sy++) {
                    const uint8_t *row = src + ((size_t)sy * (size_t)sw + (size_t)x0) * 4;
                    for (int sx = x0; sx < x1; sx++, row += 4) {
                        b += row[0]; g += row[1]; r += row[2]; a += row[3]; cnt++;
                    }
                }
                if (cnt == 0) cnt = 1;
                uint8_t *dp = dst + ((size_t)y * (size_t)tw + (size_t)x) * 4;
                dp[0] = (uint8_t)(b / cnt);
                dp[1] = (uint8_t)(g / cnt);
                dp[2] = (uint8_t)(r / cnt);
                dp[3] = (uint8_t)(a / cnt);
            }
        }
    } else {
        for (int y = 0; y < th; y++) {
            double fy = oy + ((double)y + 0.5) * crop_h / (double)th - 0.5;
            if (fy < 0.0) fy = 0.0;
            if (fy > (double)(sh - 1)) fy = (double)(sh - 1);
            int y0 = (int)fy, y1 = (y0 + 1 < sh) ? y0 + 1 : y0;
            double wy = fy - (double)y0;
            for (int x = 0; x < tw; x++) {
                double fx = ox + ((double)x + 0.5) * crop_w / (double)tw - 0.5;
                if (fx < 0.0) fx = 0.0;
                if (fx > (double)(sw - 1)) fx = (double)(sw - 1);
                int x0 = (int)fx, x1 = (x0 + 1 < sw) ? x0 + 1 : x0;
                double wx = fx - (double)x0;
                const uint8_t *p00 = src + ((size_t)y0 * (size_t)sw + (size_t)x0) * 4;
                const uint8_t *p10 = src + ((size_t)y0 * (size_t)sw + (size_t)x1) * 4;
                const uint8_t *p01 = src + ((size_t)y1 * (size_t)sw + (size_t)x0) * 4;
                const uint8_t *p11 = src + ((size_t)y1 * (size_t)sw + (size_t)x1) * 4;
                uint8_t *dp = dst + ((size_t)y * (size_t)tw + (size_t)x) * 4;
                for (int c = 0; c < 4; c++) {
                    double v = (p00[c] * (1.0 - wx) + p10[c] * wx) * (1.0 - wy) +
                               (p01[c] * (1.0 - wx) + p11[c] * wx) * wy;
                    if (v < 0.0) v = 0.0;
                    if (v > 255.0) v = 255.0;
                    dp[c] = (uint8_t)(v + 0.5);
                }
            }
        }
    }
    return dst;
}

static uint8_t *decode_png_bytes(const uint8_t *data, size_t len, int tw, int th) {
    png_image img;
    memset(&img, 0, sizeof(img));
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&img, data, len)) return NULL;
    if (img.width == 0 || img.height == 0 || img.width > 4096 || img.height > 4096) {
        png_image_free(&img);
        return NULL;
    }
    img.format = PNG_FORMAT_BGRA;
    uint8_t *raw = malloc(PNG_IMAGE_SIZE(img));
    if (!raw) { png_image_free(&img); return NULL; }
    if (!png_image_finish_read(&img, NULL, raw, 0, NULL)) { free(raw); return NULL; }
    size_t npix = (size_t)img.width * (size_t)img.height;
    for (size_t i = 0; i < npix; i++) {
        uint8_t *p = raw + i * 4;
        uint32_t a = p[3];
        if (a < 255) {
            p[0] = (uint8_t)((p[0] * a + 127U) / 255U);
            p[1] = (uint8_t)((p[1] * a + 127U) / 255U);
            p[2] = (uint8_t)((p[2] * a + 127U) / 255U);
        }
    }
    if ((int)img.width == tw && (int)img.height == th) return raw;
    uint8_t *scaled = scale_cover_bgra(raw, (int)img.width, (int)img.height, tw, th);
    free(raw);
    return scaled;
}

static uint8_t *decode_jpeg_bytes(tjhandle tj, const uint8_t *jpg, size_t len, int tw, int th) {
    int w = 0, h = 0, subsamp = 0, cspace = 0;
    if (tjDecompressHeader3(tj, jpg, (unsigned long)len, &w, &h, &subsamp, &cspace) != 0) return NULL;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return NULL;

    int nsf = 0;
    tjscalingfactor *sf = tjGetScalingFactors(&nsf);
    int dw = w, dh = h;
    for (int i = 0; i < nsf; i++) {
        int sw = TJSCALED(w, sf[i]);
        int sh = TJSCALED(h, sf[i]);
        if (sw >= tw && sh >= th && sw < dw) { dw = sw; dh = sh; }
    }

    uint8_t *raw = malloc((size_t)dw * (size_t)dh * 4);
    if (!raw) return NULL;
    if (tjDecompress2(tj, jpg, (unsigned long)len, raw, dw, 0, dh, TJPF_BGRA, TJFLAG_FASTDCT) != 0) {
        free(raw);
        return NULL;
    }
    if (dw == tw && dh == th) return raw;
    uint8_t *scaled = scale_cover_bgra(raw, dw, dh, tw, th);
    free(raw);
    return scaled;
}

static uint8_t *decode_image_path_or_url(const CoverCache *cc, tjhandle tj, CURL **curl_slot,
                                         bool *pruned_once, const char *path, int tw, int th) {
    size_t len = 0;
    uint8_t *raw = NULL;

    if (is_remote_url(path)) {
        char cpath[PATH_MAX];
        snprintf(cpath, sizeof(cpath), "%s/%016llx.img", cc->cache_dir, (unsigned long long)fnv1a_64(path));
        raw = load_file_bytes(cpath, &len);
        if (!raw) {
            if (!*pruned_once) {
                mkdir_p(cc->cache_dir);
                prune_disk_cache(cc->cache_dir);
                *pruned_once = true;
            }
            if (!*curl_slot) *curl_slot = curl_easy_init();
            if (*curl_slot) {
                RawBuf rb = {0};
                curl_easy_reset(*curl_slot);
                curl_easy_setopt(*curl_slot, CURLOPT_URL, path);
                curl_easy_setopt(*curl_slot, CURLOPT_USERAGENT, "wlplay/1.0");
                curl_easy_setopt(*curl_slot, CURLOPT_WRITEFUNCTION, curl_raw_cb);
                curl_easy_setopt(*curl_slot, CURLOPT_WRITEDATA, &rb);
                curl_easy_setopt(*curl_slot, CURLOPT_FOLLOWLOCATION, 1L);
                curl_easy_setopt(*curl_slot, CURLOPT_TIMEOUT, 10L);
                curl_easy_setopt(*curl_slot, CURLOPT_NOSIGNAL, 1L);
                CURLcode rc = curl_easy_perform(*curl_slot);
                long code = 0;
                curl_easy_getinfo(*curl_slot, CURLINFO_RESPONSE_CODE, &code);
                if (rc == CURLE_OK && code == 200 && rb.data && rb.len > 64) {
                    char tmp[PATH_MAX + 16];
                    snprintf(tmp, sizeof(tmp), "%s.tmp", cpath);
                    FILE *f = fopen(tmp, "wb");
                    if (f) {
                        fwrite(rb.data, 1, rb.len, f);
                        fclose(f);
                        rename(tmp, cpath);
                    }
                    raw = rb.data;
                    len = rb.len;
                } else {
                    free(rb.data);
                }
            }
        }
    } else {
        raw = load_file_bytes(path, &len);
    }

    if (!raw || len < 8) { free(raw); return NULL; }
    uint8_t *bgra = NULL;
    if (raw[0] == 0x89 && raw[1] == 'P' && raw[2] == 'N' && raw[3] == 'G')
        bgra = decode_png_bytes(raw, len, tw, th);
    else if (tj)
        bgra = decode_jpeg_bytes(tj, raw, len, tw, th);
    free(raw);
    return bgra;
}

static void *cover_worker_main(void *arg) {
    CoverCache *cc = arg;
    tjhandle tj = tjInitDecompress();
    CURL *curl = NULL; /* Lazily initialized ONLY on first Store/Wishlist remote URL */
    bool pruned = false;

    for (;;) {
        pthread_mutex_lock(&cc->mu);
        while (!cc->req_head && !cc->stop) pthread_cond_wait(&cc->cv, &cc->mu);
        if (cc->stop) {
            pthread_mutex_unlock(&cc->mu);
            break;
        }
        CoverJob *job = cc->req_head;
        cc->req_head = job->next;
        if (!cc->req_head) cc->req_tail = NULL;
        cc->req_count--;
        job->next = NULL;
        safe_copy(cc->inflight_path, sizeof(cc->inflight_path), job->path);
        cc->inflight_tw = job->tw;
        cc->inflight_th = job->th;
        pthread_mutex_unlock(&cc->mu);

        job->bgra = decode_image_path_or_url(cc, tj, &curl, &pruned, job->path, job->tw, job->th);
        job->ok = (job->bgra != NULL);

        pthread_mutex_lock(&cc->mu);
        cc->inflight_path[0] = '\0';
        cc->inflight_tw = 0;
        cc->inflight_th = 0;
        if (cc->done_tail) cc->done_tail->next = job;
        else cc->done_head = job;
        cc->done_tail = job;
        pthread_mutex_unlock(&cc->mu);

        uint64_t one = 1;
        ssize_t _w = write(cc->efd, &one, sizeof(one));
        (void)_w;
    }

    if (curl) curl_easy_cleanup(curl);
    if (tj) tjDestroy(tj);
    return NULL;
}

CoverCache *covers_create(void) {
    CoverCache *cc = calloc(1, sizeof(*cc));
    if (!cc) return NULL;
    const char *home = getenv("HOME");
    if (!home) home = "/tmp";
    const char *xdg = getenv("XDG_CACHE_HOME");
    if (xdg && *xdg) snprintf(cc->cache_dir, sizeof(cc->cache_dir), "%s/wlplay/store", xdg);
    else snprintf(cc->cache_dir, sizeof(cc->cache_dir), "%s/.cache/wlplay/store", home);

    cc->efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    pthread_mutex_init(&cc->mu, NULL);
    pthread_cond_init(&cc->cv, NULL);
    pthread_create(&cc->thr, NULL, cover_worker_main, cc);
    return cc;
}

void covers_destroy(CoverCache *cc) {
    if (!cc) return;
    pthread_mutex_lock(&cc->mu);
    cc->stop = true;
    pthread_cond_signal(&cc->cv);
    pthread_mutex_unlock(&cc->mu);
    pthread_join(cc->thr, NULL);

    for (int i = 0; i < cc->lru_count; i++) {
        if (cc->lru[i].surf) cairo_surface_destroy(cc->lru[i].surf);
    }
    while (cc->req_head) {
        CoverJob *n = cc->req_head->next;
        free(cc->req_head->bgra);
        free(cc->req_head);
        cc->req_head = n;
    }
    while (cc->done_head) {
        CoverJob *n = cc->done_head->next;
        free(cc->done_head->bgra);
        free(cc->done_head);
        cc->done_head = n;
    }
    if (cc->efd >= 0) close(cc->efd);
    pthread_cond_destroy(&cc->cv);
    pthread_mutex_destroy(&cc->mu);
    free(cc);
}

int covers_get_fd(const CoverCache *cc) { return cc ? cc->efd : -1; }

static int find_lru_slot(CoverCache *cc, const char *path, int tw, int th) {
    for (int i = 0; i < cc->lru_count; i++) {
        if (cc->lru[i].path[0] && cc->lru[i].tw == tw && cc->lru[i].th == th &&
            strcmp(cc->lru[i].path, path) == 0)
            return i;
    }
    return -1;
}

static void evict_entry(CoverCache *cc, int idx) {
    if (cc->lru[idx].surf) {
        cairo_surface_destroy(cc->lru[idx].surf);
        cc->lru[idx].surf = NULL;
    }
    cc->lru_bytes = (cc->lru_bytes >= cc->lru[idx].bytes) ? (cc->lru_bytes - cc->lru[idx].bytes) : 0;
    cc->lru[idx].bytes = 0;
    cc->lru[idx].path[0] = '\0';
    cc->lru[idx].tw = 0;
    cc->lru[idx].th = 0;
    cc->lru[idx].failed = false;
}

static void enforce_byte_budget(CoverCache *cc, int keep_slot) {
    bool evicted = false;
    while (cc->lru_bytes > MAX_LRU_BYTES) {
        int oldest = -1;
        for (int i = 0; i < cc->lru_count; i++) {
            if (i == keep_slot || !cc->lru[i].surf) continue;
            if (oldest < 0 || cc->lru[i].lru_tick < cc->lru[oldest].lru_tick) oldest = i;
        }
        if (oldest < 0) break;
        evict_entry(cc, oldest);
        evicted = true;
    }
    if (evicted) malloc_trim(0);
}

static int alloc_lru_slot(CoverCache *cc) {
    for (int i = 0; i < cc->lru_count; i++) {
        if (!cc->lru[i].path[0] && !cc->lru[i].surf) return i;
    }
    if (cc->lru_count < MAX_LRU_SURFACES) return cc->lru_count++;
    int oldest = 0;
    for (int i = 1; i < cc->lru_count; i++) {
        if (cc->lru[i].lru_tick < cc->lru[oldest].lru_tick) oldest = i;
    }
    evict_entry(cc, oldest);
    return oldest;
}

static void free_bgra_cb(void *data) { free(data); }

static cairo_surface_t *insert_decoded(CoverCache *cc, const char *path, int tw, int th,
                                       uint8_t *bgra, bool ok) {
    int slot = find_lru_slot(cc, path, tw, th);
    if (slot < 0) slot = alloc_lru_slot(cc);
    CacheEntry *e = &cc->lru[slot];
    evict_entry(cc, slot);
    safe_copy(e->path, sizeof(e->path), path);
    e->tw = tw;
    e->th = th;
    e->lru_tick = ++cc->tick;
    e->failed = !ok;

    if (ok && bgra) {
        static const cairo_user_data_key_t key = {0};
        cairo_surface_t *s = cairo_image_surface_create_for_data(
            bgra, CAIRO_FORMAT_ARGB32, tw, th, tw * 4);
        if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS) {
            cairo_surface_set_user_data(s, &key, bgra, free_bgra_cb);
            e->surf = s;
            e->bytes = (size_t)tw * (size_t)th * 4;
            cc->lru_bytes += e->bytes;
            enforce_byte_budget(cc, slot);
            return s;
        }
        cairo_surface_destroy(s);
        free(bgra);
        e->failed = true;
    } else {
        free(bgra);
    }
    return NULL;
}

bool covers_pump(CoverCache *cc) {
    if (!cc) return false;
    uint64_t val = 0;
    ssize_t _r = read(cc->efd, &val, sizeof(val));
    (void)_r;

    pthread_mutex_lock(&cc->mu);
    CoverJob *list = cc->done_head;
    cc->done_head = cc->done_tail = NULL;
    pthread_mutex_unlock(&cc->mu);

    bool any = false;
    while (list) {
        CoverJob *job = list;
        list = job->next;
        if (insert_decoded(cc, job->path, job->tw, job->th, job->bgra, job->ok)) any = true;
        free(job);
    }
    return any;
}

cairo_surface_t *covers_get(CoverCache *cc, const char *path, int tw, int th) {
    if (!cc || !path || !*path || tw <= 0 || th <= 0) return NULL;
    int slot = find_lru_slot(cc, path, tw, th);
    if (slot >= 0) {
        cc->lru[slot].lru_tick = ++cc->tick;
        if (cc->lru[slot].surf || cc->lru[slot].failed) return cc->lru[slot].surf;
    }

    pthread_mutex_lock(&cc->mu);
    bool dup = (cc->inflight_tw == tw && cc->inflight_th == th && strcmp(cc->inflight_path, path) == 0);
    if (!dup) {
        for (CoverJob *q = cc->req_head; q; q = q->next) {
            if (q->tw == tw && q->th == th && strcmp(q->path, path) == 0) { dup = true; break; }
        }
    }
    if (!dup) {
        while (cc->req_count >= MAX_PENDING_JOBS && cc->req_head) {
            if (cc->req_head == cc->req_tail) {
                free(cc->req_head);
                cc->req_head = cc->req_tail = NULL;
            } else {
                CoverJob *prev = cc->req_head;
                while (prev->next && prev->next != cc->req_tail) prev = prev->next;
                free(cc->req_tail);
                prev->next = NULL;
                cc->req_tail = prev;
            }
            cc->req_count--;
        }
        CoverJob *j = calloc(1, sizeof(*j));
        if (j) {
            safe_copy(j->path, sizeof(j->path), path);
            j->tw = tw;
            j->th = th;
            j->next = cc->req_head;
            cc->req_head = j;
            if (!cc->req_tail) cc->req_tail = j;
            cc->req_count++;
            pthread_cond_signal(&cc->cv);
        }
    }
    pthread_mutex_unlock(&cc->mu);
    return NULL;
}

cairo_surface_t *covers_get_sync(CoverCache *cc, const char *path, int tw, int th) {
    if (!cc || !path || !*path || tw <= 0 || th <= 0) return NULL;
    int slot = find_lru_slot(cc, path, tw, th);
    if (slot >= 0) {
        cc->lru[slot].lru_tick = ++cc->tick;
        return cc->lru[slot].surf;
    }
    tjhandle tj = tjInitDecompress();
    CURL *c = NULL;
    bool pruned = false;
    uint8_t *bgra = decode_image_path_or_url(cc, tj, &c, &pruned, path, tw, th);
    if (c) curl_easy_cleanup(c);
    if (tj) tjDestroy(tj);
    return insert_decoded(cc, path, tw, th, bgra, bgra != NULL);
}
