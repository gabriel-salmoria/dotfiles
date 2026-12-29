#define _GNU_SOURCE
#include "covers.h"
#include "model.h"
#include <curl/curl.h>
#include <dirent.h>
#include <limits.h>
#include <malloc.h>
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
#define MAX_LRU_BYTES    (6U * 1024U * 1024U)
#define MAX_PENDING_JOBS 32
#define MAX_DISK_BYTES   (48ULL * 1024ULL * 1024ULL)

typedef struct {
    char url[160];
    int target_px;
    size_t bytes;
    cairo_surface_t *surf;
    uint64_t lru_tick;
    bool failed;
} CacheEntry;

typedef struct CoverJob {
    char url[160];
    int target_px;
    uint8_t *bgra;
    bool ok;
    struct CoverJob *next;
} CoverJob;

struct CoverCache {
    char cache_dir[PATH_MAX];
    int efd;
    pthread_t thr;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool stop;
    bool clear_disk_req;

    CoverJob *req_head, *req_tail;
    int req_count;
    char inflight_url[160];
    int inflight_px;
    CoverJob *done_head, *done_tail;

    CacheEntry lru[MAX_LRU_SURFACES];
    int lru_count;
    size_t lru_bytes;
    uint64_t tick;
};

static uint64_t fnv1a_64(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    while (*s) {
        h ^= (uint8_t)*s++;
        h *= 1099511628211ULL;
    }
    return h;
}

static void mkdir_p(const char *path) {
    char tmp[PATH_MAX];
    str_copy(tmp, sizeof(tmp), path);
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

static size_t raw_write_cb(void *ptr, size_t size, size_t nmemb, void *ud) {
    size_t n = size * nmemb;
    RawBuf *rb = ud;
    if (rb->len + n > 4 * 1024 * 1024) return 0; /* cap 4 MiB */
    if (rb->len + n > rb->cap) {
        size_t ncap = rb->cap ? rb->cap * 2 : 16384;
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
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz <= 0 || sz > 4 * 1024 * 1024) { fclose(f); return NULL; }
    rewind(f);
    uint8_t *buf = malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    size_t rn = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (rn != (size_t)sz) { free(buf); return NULL; }
    *out_len = rn;
    return buf;
}

/* Crisp box/bilinear square downscale from src (sw x sh BGRA) into dst (tw x tw BGRA). */
static uint8_t *scale_square_bgra(const uint8_t *src, int sw, int sh, int tw) {
    uint8_t *dst = malloc((size_t)tw * (size_t)tw * 4);
    if (!dst) return NULL;
    int side = sw < sh ? sw : sh;
    int ox = (sw - side) / 2;
    int oy = (sh - side) / 2;

    for (int y = 0; y < tw; y++) {
        double fy0 = oy + (double)y * side / tw;
        double fy1 = oy + (double)(y + 1) * side / tw;
        int y0 = (int)fy0;
        int y1 = (int)fy1;
        if (y1 <= y0) y1 = y0 + 1;
        if (y1 > sh) y1 = sh;
        for (int x = 0; x < tw; x++) {
            double fx0 = ox + (double)x * side / tw;
            double fx1 = ox + (double)(x + 1) * side / tw;
            int x0 = (int)fx0;
            int x1 = (int)fx1;
            if (x1 <= x0) x1 = x0 + 1;
            if (x1 > sw) x1 = sw;
            uint32_t b = 0, g = 0, r = 0, cnt = 0;
            for (int sy = y0; sy < y1; sy++) {
                const uint8_t *row = src + ((size_t)sy * (size_t)sw + (size_t)x0) * 4;
                for (int sx = x0; sx < x1; sx++, row += 4) {
                    b += row[0]; g += row[1]; r += row[2]; cnt++;
                }
            }
            if (cnt == 0) cnt = 1;
            uint8_t *dp = dst + ((size_t)y * (size_t)tw + (size_t)x) * 4;
            dp[0] = (uint8_t)(b / cnt);
            dp[1] = (uint8_t)(g / cnt);
            dp[2] = (uint8_t)(r / cnt);
            dp[3] = 255;
        }
    }
    return dst;
}

static uint8_t *decode_jpeg_to_square(tjhandle tj, const uint8_t *jpg, size_t len, int target_px) {
    int w = 0, h = 0, subsamp = 0, cspace = 0;
    if (tjDecompressHeader3(tj, jpg, (unsigned long)len, &w, &h, &subsamp, &cspace) != 0)
        return NULL;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return NULL;

    /* Pick nearest turbojpeg scaling factor >= target_px for fast decode */
    int nsf = 0;
    tjscalingfactor *sf = tjGetScalingFactors(&nsf);
    int dw = w, dh = h;
    for (int i = 0; i < nsf; i++) {
        int sw = TJSCALED(w, sf[i]);
        int sh = TJSCALED(h, sf[i]);
        if (sw >= target_px && sh >= target_px && sw < dw) {
            dw = sw;
            dh = sh;
        }
    }

    uint8_t *raw = malloc((size_t)dw * (size_t)dh * 4);
    if (!raw) return NULL;
    if (tjDecompress2(tj, jpg, (unsigned long)len, raw, dw, 0, dh, TJPF_BGRA, TJFLAG_FASTDCT) != 0) {
        free(raw);
        return NULL;
    }
    if (dw == target_px && dh == target_px) return raw;
    uint8_t *scaled = scale_square_bgra(raw, dw, dh, target_px);
    free(raw);
    return scaled;
}

typedef struct {
    char name[64];
    time_t mtime;
    uint64_t size;
} DiskEntry;

static int cmp_disk_mtime(const void *a, const void *b) {
    const DiskEntry *da = a, *db = b;
    if (da->mtime < db->mtime) return -1;
    if (da->mtime > db->mtime) return 1;
    return 0;
}

static void prune_disk_cache(const char *dir, uint64_t max_bytes) {
    DIR *d = opendir(dir);
    if (!d) return;
    DiskEntry *arr = NULL;
    size_t count = 0, cap = 0;
    uint64_t total = 0;
    struct dirent *de;
    char path[PATH_MAX + 96];
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (max_bytes == 0) {
            unlink(path);
            continue;
        }
        if (count == cap) {
            size_t ncap = cap ? cap * 2 : 128;
            DiskEntry *p = realloc(arr, ncap * sizeof(DiskEntry));
            if (!p) break;
            arr = p;
            cap = ncap;
        }
        str_copy(arr[count].name, sizeof(arr[count].name), de->d_name);
        arr[count].mtime = st.st_mtime;
        arr[count].size = (uint64_t)st.st_size;
        total += (uint64_t)st.st_size;
        count++;
    }
    closedir(d);

    if (max_bytes > 0 && total > max_bytes && count > 0) {
        qsort(arr, count, sizeof(DiskEntry), cmp_disk_mtime);
        for (size_t i = 0; i < count && total > max_bytes; i++) {
            snprintf(path, sizeof(path), "%s/%s", dir, arr[i].name);
            if (unlink(path) == 0) {
                if (total >= arr[i].size) total -= arr[i].size;
                else total = 0;
            }
        }
    }
    free(arr);
}

static void *cover_worker_main(void *arg) {
    CoverCache *cc = arg;
    prune_disk_cache(cc->cache_dir, MAX_DISK_BYTES);
    CURL *c = curl_easy_init();
    tjhandle tj = tjInitDecompress();

    for (;;) {
        pthread_mutex_lock(&cc->mu);
        while (!cc->req_head && !cc->clear_disk_req && !cc->stop)
            pthread_cond_wait(&cc->cv, &cc->mu);
        if (cc->stop) {
            pthread_mutex_unlock(&cc->mu);
            break;
        }
        if (cc->clear_disk_req) {
            cc->clear_disk_req = false;
            pthread_mutex_unlock(&cc->mu);
            prune_disk_cache(cc->cache_dir, 0);
            continue;
        }
        CoverJob *job = cc->req_head;
        cc->req_head = job->next;
        if (!cc->req_head) cc->req_tail = NULL;
        cc->req_count--;
        job->next = NULL;
        str_copy(cc->inflight_url, sizeof(cc->inflight_url), job->url);
        cc->inflight_px = job->target_px;
        pthread_mutex_unlock(&cc->mu);

        char path[PATH_MAX + 32];
        snprintf(path, sizeof(path), "%s/%016llx.jpg",
                 cc->cache_dir, (unsigned long long)fnv1a_64(job->url));

        size_t jlen = 0;
        uint8_t *jpg = load_file_bytes(path, &jlen);
        if (!jpg && c) {
            RawBuf rb = {0};
            curl_easy_reset(c);
            curl_easy_setopt(c, CURLOPT_URL, job->url);
            curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, raw_write_cb);
            curl_easy_setopt(c, CURLOPT_WRITEDATA, &rb);
            curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(c, CURLOPT_TIMEOUT, 10L);
            curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
            CURLcode rc = curl_easy_perform(c);
            long code = 0;
            curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
            if (rc == CURLE_OK && code == 200 && rb.data && rb.len > 64) {
                char tmp[PATH_MAX + 48];
                snprintf(tmp, sizeof(tmp), "%s.tmp", path);
                FILE *f = fopen(tmp, "wb");
                if (f) {
                    fwrite(rb.data, 1, rb.len, f);
                    fclose(f);
                    rename(tmp, path);
                }
                jpg = rb.data;
                jlen = rb.len;
            } else {
                free(rb.data);
            }
        }

        if (jpg && tj) {
            job->bgra = decode_jpeg_to_square(tj, jpg, jlen, job->target_px);
            job->ok = (job->bgra != NULL);
        }
        free(jpg);

        pthread_mutex_lock(&cc->mu);
        cc->inflight_url[0] = '\0';
        cc->inflight_px = 0;
        if (cc->done_tail) cc->done_tail->next = job;
        else cc->done_head = job;
        cc->done_tail = job;
        pthread_mutex_unlock(&cc->mu);

        uint64_t one = 1;
        ssize_t _w = write(cc->efd, &one, sizeof(one));
        (void)_w;
    }

    if (tj) tjDestroy(tj);
    if (c) curl_easy_cleanup(c);
    return NULL;
}

CoverCache *covers_create(void) {
    CoverCache *cc = calloc(1, sizeof(CoverCache));
    if (!cc) return NULL;
    const char *home = getenv("HOME");
    if (!home) home = "/tmp";
    const char *xdg = getenv("XDG_CACHE_HOME");
    if (xdg && *xdg) snprintf(cc->cache_dir, sizeof(cc->cache_dir), "%s/wlspot/covers", xdg);
    else snprintf(cc->cache_dir, sizeof(cc->cache_dir), "%s/.cache/wlspot/covers", home);
    mkdir_p(cc->cache_dir);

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

static int find_lru_slot(CoverCache *cc, const char *url, int px) {
    for (int i = 0; i < cc->lru_count; i++) {
        if (cc->lru[i].url[0] && cc->lru[i].target_px == px && strcmp(cc->lru[i].url, url) == 0)
            return i;
    }
    return -1;
}

static void evict_entry(CoverCache *cc, int idx) {
    if (cc->lru[idx].surf) {
        cairo_surface_destroy(cc->lru[idx].surf);
        cc->lru[idx].surf = NULL;
    }
    if (cc->lru_bytes >= cc->lru[idx].bytes) cc->lru_bytes -= cc->lru[idx].bytes;
    else cc->lru_bytes = 0;
    cc->lru[idx].bytes = 0;
    cc->lru[idx].url[0] = '\0';
    cc->lru[idx].target_px = 0;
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
        if (!cc->lru[i].url[0] && !cc->lru[i].surf) return i;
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

bool covers_pump(CoverCache *cc) {
    if (!cc) return false;
    uint64_t val;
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

        int slot = find_lru_slot(cc, job->url, job->target_px);
        if (slot < 0) slot = alloc_lru_slot(cc);
        CacheEntry *e = &cc->lru[slot];
        evict_entry(cc, slot);
        str_copy(e->url, sizeof(e->url), job->url);
        e->target_px = job->target_px;
        e->lru_tick = ++cc->tick;
        e->failed = !job->ok;

        if (job->ok && job->bgra) {
            static const cairo_user_data_key_t key = {0};
            cairo_surface_t *s = cairo_image_surface_create_for_data(
                job->bgra, CAIRO_FORMAT_ARGB32, job->target_px, job->target_px,
                job->target_px * 4);
            if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS) {
                cairo_surface_set_user_data(s, &key, job->bgra, free_bgra_cb);
                e->surf = s;
                e->bytes = (size_t)job->target_px * (size_t)job->target_px * 4;
                cc->lru_bytes += e->bytes;
                enforce_byte_budget(cc, slot);
                any = true;
            } else {
                cairo_surface_destroy(s);
                free(job->bgra);
                e->failed = true;
            }
            job->bgra = NULL;
        }
        free(job->bgra);
        free(job);
    }
    return any;
}

cairo_surface_t *covers_get(CoverCache *cc, const char *url, int target_px) {
    if (!cc || !url || !*url || target_px <= 0) return NULL;
    int slot = find_lru_slot(cc, url, target_px);
    if (slot >= 0) {
        cc->lru[slot].lru_tick = ++cc->tick;
        if (cc->lru[slot].surf || cc->lru[slot].failed)
            return cc->lru[slot].surf;
    }

    /* Check if already inflight or queued; otherwise push to head (LIFO = visible-first!) */
    pthread_mutex_lock(&cc->mu);
    bool dup = (cc->inflight_px == target_px && strcmp(cc->inflight_url, url) == 0);
    if (!dup) {
        for (CoverJob *q = cc->req_head; q; q = q->next) {
            if (q->target_px == target_px && strcmp(q->url, url) == 0) {
                dup = true;
                break;
            }
        }
    }
    if (!dup) {
        /* If queue is full of older offscreen requests, drop stalest tail job */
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
        CoverJob *j = calloc(1, sizeof(CoverJob));
        if (j) {
            str_copy(j->url, sizeof(j->url), url);
            j->target_px = target_px;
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

void covers_clear_disk(CoverCache *cc) {
    if (!cc) return;
    pthread_mutex_lock(&cc->mu);
    cc->clear_disk_req = true;
    pthread_cond_signal(&cc->cv);
    pthread_mutex_unlock(&cc->mu);
}
