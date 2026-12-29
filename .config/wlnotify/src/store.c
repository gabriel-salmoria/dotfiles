#define _GNU_SOURCE
#include "store.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <setjmp.h>
#include <jpeglib.h>
#include <png.h>
#include <sys/stat.h>
#include <time.h>

int64_t wln_now_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000LL);
}

int64_t wln_now_wall_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec;
}

/* Strip lightweight Pango/HTML tags, decode common XML entities, collapse whitespace to 1 line */
void wln_clean_text(const char *src, char *dst, size_t dsz) {
    if (!dst || dsz == 0) return;
    dst[0] = '\0';
    if (!src || !src[0]) return;

    size_t out = 0;
    bool prev_sp = true;
    const char *p = src;

    while (*p && out + 1 < dsz) {
        if (*p == '<') {
            /* Strip known markup tags (<b...>, </i>, <span ...>, <a ...>, <br/>, etc.) */
            const char *gt = strchr(p + 1, '>');
            if (gt && (gt - p) < 128 &&
                (isalpha((unsigned char)p[1]) || p[1] == '/')) {
                p = gt + 1;
                continue;
            }
        }
        char ch = *p;
        if (ch == '&') {
            if (strncmp(p, "&amp;", 5) == 0)       { ch = '&';  p += 5; }
            else if (strncmp(p, "&lt;", 4) == 0)   { ch = '<';  p += 4; }
            else if (strncmp(p, "&gt;", 4) == 0)   { ch = '>';  p += 4; }
            else if (strncmp(p, "&quot;", 6) == 0) { ch = '"';  p += 6; }
            else if (strncmp(p, "&apos;", 6) == 0) { ch = '\''; p += 6; }
            else if (strncmp(p, "&#39;", 5) == 0)  { ch = '\''; p += 5; }
            else { p++; }
        } else {
            p++;
        }

        if (ch == '\r' || ch == '\n' || ch == '\t' || ch == ' ') {
            if (!prev_sp) {
                dst[out++] = ' ';
                prev_sp = true;
            }
        } else if ((unsigned char)ch >= 0x20) {
            dst[out++] = ch;
            prev_sp = false;
        }
    }
    while (out > 0 && dst[out - 1] == ' ') out--;
    dst[out] = '\0';
}

/* ---------- Square 72x72 Center-Cropped ARGB32 Thumbnail Helpers ---------- */

static cairo_surface_t *scale_crop_surface(cairo_surface_t *src, int sw, int sh) {
    if (!src || sw <= 0 || sh <= 0) return NULL;
    cairo_surface_t *dst = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, WLN_THUMB_PX, WLN_THUMB_PX);
    if (cairo_surface_status(dst) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(dst);
        return NULL;
    }
    cairo_t *cr = cairo_create(dst);
    int side = sw < sh ? sw : sh;
    double scale = (double)WLN_THUMB_PX / (double)side;
    double ox = ((double)WLN_THUMB_PX - (double)sw * scale) * 0.5;
    double oy = ((double)WLN_THUMB_PX - (double)sh * scale) * 0.5;

    cairo_translate(cr, ox, oy);
    cairo_scale(cr, scale, scale);
    cairo_set_source_surface(cr, src, 0.0, 0.0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_destroy(cr);
    return dst;
}

cairo_surface_t *wln_thumb_from_rgba(const uint8_t *data, int w, int h, int stride,
                                     bool has_alpha, int channels) {
    if (!data || w <= 0 || h <= 0 || w > 4096 || h > 4096 || stride <= 0) return NULL;
    if (channels < 3 || channels > 4) return NULL;

    cairo_surface_t *tmp = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(tmp) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(tmp);
        return NULL;
    }
    uint8_t *dst = cairo_image_surface_get_data(tmp);
    int dstride = cairo_image_surface_get_stride(tmp);
    for (int y = 0; y < h; y++) {
        const uint8_t *sr = data + (size_t)y * (size_t)stride;
        uint32_t *dr = (uint32_t *)(dst + (size_t)y * (size_t)dstride);
        for (int x = 0; x < w; x++) {
            uint32_t r = sr[x * channels + 0];
            uint32_t g = sr[x * channels + 1];
            uint32_t b = sr[x * channels + 2];
            uint32_t a = (has_alpha && channels == 4) ? sr[x * channels + 3] : 255U;
            if (a < 255U) {
                r = (r * a + 127U) / 255U;
                g = (g * a + 127U) / 255U;
                b = (b * a + 127U) / 255U;
            }
            dr[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    cairo_surface_mark_dirty(tmp);
    cairo_surface_t *out = scale_crop_surface(tmp, w, h);
    cairo_surface_destroy(tmp);
    return out;
}

static cairo_surface_t *load_png_thumb(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    uint8_t sig[8];
    if (fread(sig, 1, 8, fp) != 8 || png_sig_cmp(sig, 0, 8) != 0) {
        fclose(fp);
        return NULL;
    }
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png) { fclose(fp); return NULL; }
    png_infop info = png_create_info_struct(png);
    if (!info) { png_destroy_read_struct(&png, NULL, NULL); fclose(fp); return NULL; }

    uint8_t *buf = NULL;
    png_bytep *rows = NULL;
    if (setjmp(png_jmpbuf(png))) {
        free(rows);
        free(buf);
        png_destroy_read_struct(&png, &info, NULL);
        fclose(fp);
        return NULL;
    }
    png_init_io(png, fp);
    png_set_sig_bytes(png, 8);
    png_read_info(png, info);

    png_uint_32 w = png_get_image_width(png, info);
    png_uint_32 h = png_get_image_height(png, info);
    int ctype = png_get_color_type(png, info);
    int bdepth = png_get_bit_depth(png, info);

    if (w == 0 || h == 0 || w > 8192 || h > 8192) {
        png_destroy_read_struct(&png, &info, NULL);
        fclose(fp);
        return NULL;
    }
    if (bdepth == 16) png_set_strip_16(png);
    if (ctype == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
    if (ctype == PNG_COLOR_TYPE_GRAY && bdepth < 8) png_set_expand_gray_1_2_4_to_8(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
    if (ctype == PNG_COLOR_TYPE_RGB || ctype == PNG_COLOR_TYPE_GRAY || ctype == PNG_COLOR_TYPE_PALETTE)
        png_set_filler(png, 0xFF, PNG_FILLER_AFTER);
    if (ctype == PNG_COLOR_TYPE_GRAY || ctype == PNG_COLOR_TYPE_GRAY_ALPHA)
        png_set_gray_to_rgb(png);
    png_read_update_info(png, info);

    size_t rowbytes = png_get_rowbytes(png, info);
    buf = malloc(rowbytes * (size_t)h);
    rows = malloc(sizeof(png_bytep) * (size_t)h);
    if (!buf || !rows) {
        free(rows);
        free(buf);
        png_destroy_read_struct(&png, &info, NULL);
        fclose(fp);
        return NULL;
    }
    for (png_uint_32 y = 0; y < h; y++) rows[y] = buf + (size_t)y * rowbytes;
    png_read_image(png, rows);
    png_destroy_read_struct(&png, &info, NULL);
    fclose(fp);
    free(rows);

    cairo_surface_t *out = wln_thumb_from_rgba(buf, (int)w, (int)h, (int)rowbytes, true, 4);
    free(buf);
    return out;
}

typedef struct {
    struct jpeg_error_mgr pub;
    jmp_buf env;
} WlnJpegErr;

static void jpeg_err_exit(j_common_ptr cinfo) {
    WlnJpegErr *e = (WlnJpegErr *)cinfo->err;
    longjmp(e->env, 1);
}

static cairo_surface_t *load_jpeg_thumb(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    uint8_t sig[2];
    if (fread(sig, 1, 2, fp) != 2 || sig[0] != 0xff || sig[1] != 0xd8) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);

    struct jpeg_decompress_struct cinfo;
    WlnJpegErr jerr;
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpeg_err_exit;
    uint8_t *buf = NULL;
    if (setjmp(jerr.env)) {
        free(buf);
        jpeg_destroy_decompress(&cinfo);
        fclose(fp);
        return NULL;
    }
    jpeg_create_decompress(&cinfo);
    jpeg_stdio_src(&cinfo, fp);
    jpeg_read_header(&cinfo, TRUE);
    cinfo.out_color_space = JCS_RGB;
    /* Fast DCT downscale for huge images */
    if (cinfo.image_width > 512 && cinfo.image_height > 512) {
        cinfo.scale_num = 1;
        cinfo.scale_denom = 4;
    }
    jpeg_start_decompress(&cinfo);
    int w = (int)cinfo.output_width;
    int h = (int)cinfo.output_height;
    int ch = (int)cinfo.output_components;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192 || ch != 3) {
        jpeg_destroy_decompress(&cinfo);
        fclose(fp);
        return NULL;
    }
    int stride = w * 3;
    buf = malloc((size_t)stride * (size_t)h);
    if (!buf) {
        jpeg_destroy_decompress(&cinfo);
        fclose(fp);
        return NULL;
    }
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW row = buf + (size_t)cinfo.output_scanline * (size_t)stride;
        jpeg_read_scanlines(&cinfo, &row, 1);
    }
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    fclose(fp);

    cairo_surface_t *out = wln_thumb_from_rgba(buf, w, h, stride, false, 3);
    free(buf);
    return out;
}

static bool file_exists_regular(const char *p) {
    struct stat st;
    return p && p[0] && stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

cairo_surface_t *wln_thumb_from_path(const char *raw_path) {
    if (!raw_path || !raw_path[0]) return NULL;
    const char *p = raw_path;
    if (strncmp(p, "file://", 7) == 0) p += 7;

    char resolved[512];
    if (p[0] == '/') {
        if (!file_exists_regular(p)) return NULL;
        snprintf(resolved, sizeof(resolved), "%.511s", p);
    } else {
        /* Try hicolor PNG app icon lookup for named icons without pulling in librsvg/GLib */
        const char *sizes[] = { "48x48", "64x64", "32x32", "128x128", NULL };
        bool found = false;
        for (int i = 0; sizes[i]; i++) {
            snprintf(resolved, sizeof(resolved), "/usr/share/icons/hicolor/%s/apps/%.120s.png", sizes[i], p);
            if (file_exists_regular(resolved)) { found = true; break; }
        }
        if (!found) return NULL;
    }

    cairo_surface_t *s = load_png_thumb(resolved);
    if (s) return s;
    return load_jpeg_thumb(resolved);
}

/* ---------- Notification Store ---------- */

void wln_store_init(WlnStore *st, WlnClosedCb closed_cb, void *ud) {
    memset(st, 0, sizeof(*st));
    st->next_id = 1;
    st->default_timeout_low_ms = 2200;
    st->default_timeout_norm_ms = 3200;
    st->closed_cb = closed_cb;
    st->closed_ud = ud;
}

static void notif_clear(WlnNotif *n) {
    if (n->thumb) {
        cairo_surface_destroy(n->thumb);
        n->thumb = NULL;
    }
    memset(n, 0, sizeof(*n));
}

void wln_store_free(WlnStore *st) {
    for (int i = 0; i < st->nactive; i++) notif_clear(&st->active[i]);
    st->nactive = 0;
    st->nhistory = 0;
}

static void history_record(WlnStore *st, const WlnNotif *n) {
    if (n->transient) return;
    /* Deduplicate if replacing the same notification ID */
    for (int i = 0; i < st->nhistory; i++) {
        if (st->history[i].id == n->id) {
            memmove(&st->history[i], &st->history[i + 1],
                    (size_t)(st->nhistory - 1 - i) * sizeof(WlnHistEntry));
            st->nhistory--;
            break;
        }
    }
    if (st->nhistory >= WLN_MAX_HISTORY) {
        st->nhistory = WLN_MAX_HISTORY - 1;
    }
    if (st->nhistory > 0) {
        memmove(&st->history[1], &st->history[0], (size_t)st->nhistory * sizeof(WlnHistEntry));
    }
    WlnHistEntry *h = &st->history[0];
    memset(h, 0, sizeof(*h));
    h->id = n->id;
    snprintf(h->app_name, sizeof(h->app_name), "%.63s", n->app_name);
    snprintf(h->summary, sizeof(h->summary), "%.159s", n->summary);
    snprintf(h->body, sizeof(h->body), "%.255s", n->body);
    snprintf(h->icon_name, sizeof(h->icon_name), "%.127s", n->icon_name);
    snprintf(h->usb_dev, sizeof(h->usb_dev), "%.63s", n->usb_dev);
    h->urgency = n->urgency;
    h->created_wall = n->created_wall;
    st->nhistory++;
}

static int compute_timeout_ms(const WlnStore *st, WlnUrgency urg, int32_t req_ms) {
    if (req_ms == 0) return 0;
    if (req_ms > 0) return req_ms;
    if (urg == WLN_URG_CRITICAL) return 0; /* critical stays until dismissed */
    if (urg == WLN_URG_LOW) return st->default_timeout_low_ms;
    return st->default_timeout_norm_ms;
}

uint32_t wln_store_push(WlnStore *st, WlnIncoming *in, bool *out_visible_changed) {
    if (out_visible_changed) *out_visible_changed = false;
    int64_t now_m = wln_now_mono_ms();
    int64_t now_w = wln_now_wall_sec();

    WlnNotif tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.urgency = in->urgency;
    tmp.transient = in->transient;
    tmp.resident = in->resident;
    tmp.progress = (in->progress >= 0 && in->progress <= 100) ? in->progress : -1;
    tmp.created_wall = now_w;
    tmp.created_mono = now_m;
    tmp.has_default_action = in->has_default_action;
    tmp.nactions = in->nactions < WLN_MAX_ACTIONS ? in->nactions : WLN_MAX_ACTIONS;
    for (int i = 0; i < tmp.nactions; i++) tmp.actions[i] = in->actions[i];
    tmp.thumb = in->thumb;
    in->thumb = NULL; /* ownership transferred */

    wln_clean_text(in->app_name, tmp.app_name, sizeof(tmp.app_name));
    wln_clean_text(in->summary, tmp.summary, sizeof(tmp.summary));
    wln_clean_text(in->body, tmp.body, sizeof(tmp.body));
    if (!tmp.summary[0]) {
        snprintf(tmp.summary, sizeof(tmp.summary), "%.159s", tmp.app_name[0] ? tmp.app_name : "Notification");
    }
    if (in->icon_name) snprintf(tmp.icon_name, sizeof(tmp.icon_name), "%.127s", in->icon_name);
    if (in->sync_tag)  snprintf(tmp.sync_tag, sizeof(tmp.sync_tag), "%.95s", in->sync_tag);
    if (in->usb_dev)   snprintf(tmp.usb_dev, sizeof(tmp.usb_dev), "%.63s", in->usb_dev);

    int tmo = compute_timeout_ms(st, tmp.urgency, in->timeout_ms);
    tmp.expire_mono = (tmo > 0) ? (now_m + (int64_t)tmo) : 0;

    /* Check if replacing an existing active toast (by replaces_id or synchronous tag) */
    int repl_idx = -1;
    if (in->replaces_id > 0) {
        for (int i = 0; i < st->nactive; i++) {
            if (st->active[i].id == in->replaces_id) { repl_idx = i; break; }
        }
    }
    if (repl_idx < 0 && tmp.sync_tag[0]) {
        for (int i = 0; i < st->nactive; i++) {
            if (st->active[i].sync_tag[0] && strcmp(st->active[i].sync_tag, tmp.sync_tag) == 0) {
                repl_idx = i;
                break;
            }
        }
    }

    uint32_t id;
    if (repl_idx >= 0) {
        id = st->active[repl_idx].id;
    } else if (in->replaces_id > 0) {
        id = in->replaces_id;
        if (id >= st->next_id) st->next_id = id + 1;
    } else {
        id = st->next_id++;
        if (st->next_id == 0) st->next_id = 1;
    }
    tmp.id = id;

    /* Always record non-transient notifications in history ring */
    history_record(st, &tmp);

    /* Do Not Disturb: suppress normal/low popups, let CRITICAL punch through! */
    if (st->dnd && tmp.urgency != WLN_URG_CRITICAL) {
        notif_clear(&tmp);
        if (repl_idx >= 0) {
            /* If replacing a visible toast while DND was turned on, remove old one */
            wln_store_dismiss_idx(st, repl_idx, WLN_CLOSE_CALL);
            if (out_visible_changed) *out_visible_changed = true;
        }
        return id;
    }

    if (repl_idx >= 0) {
        /* Preserve hover pause if user is hovering the replaced toast */
        bool was_hov = st->active[repl_idx].hover_paused;
        notif_clear(&st->active[repl_idx]);
        st->active[repl_idx] = tmp;
        if (was_hov && st->active[repl_idx].expire_mono > 0) {
            st->active[repl_idx].hover_paused = true;
            st->active[repl_idx].remain_ms = st->active[repl_idx].expire_mono - now_m;
            if (st->active[repl_idx].remain_ms < 500) st->active[repl_idx].remain_ms = 500;
        }
    } else {
        if (st->nactive >= WLN_MAX_ACTIVE) {
            uint32_t old_id = st->active[st->nactive - 1].id;
            notif_clear(&st->active[st->nactive - 1]);
            st->nactive--;
            if (st->closed_cb) st->closed_cb(st->closed_ud, old_id, WLN_CLOSE_EXPIRED);
        }
        /* Prepend newest at index 0 (bottom-most or top-most in stack) */
        if (st->nactive > 0) {
            memmove(&st->active[1], &st->active[0], (size_t)st->nactive * sizeof(WlnNotif));
        }
        st->active[0] = tmp;
        st->nactive++;
    }

    if (out_visible_changed) *out_visible_changed = true;
    return id;
}

bool wln_store_dismiss_idx(WlnStore *st, int idx, WlnCloseReason reason) {
    if (idx < 0 || idx >= st->nactive) return false;
    uint32_t id = st->active[idx].id;
    notif_clear(&st->active[idx]);
    if (idx < st->nactive - 1) {
        memmove(&st->active[idx], &st->active[idx + 1],
                (size_t)(st->nactive - 1 - idx) * sizeof(WlnNotif));
    }
    st->nactive--;
    if (st->closed_cb) st->closed_cb(st->closed_ud, id, reason);
    return true;
}

bool wln_store_close_id(WlnStore *st, uint32_t id, WlnCloseReason reason) {
    for (int i = 0; i < st->nactive; i++) {
        if (st->active[i].id == id) return wln_store_dismiss_idx(st, i, reason);
    }
    return false;
}

bool wln_store_dismiss_all(WlnStore *st, WlnCloseReason reason) {
    if (st->nactive == 0) return false;
    while (st->nactive > 0) {
        wln_store_dismiss_idx(st, 0, reason);
    }
    return true;
}

bool wln_store_restore_latest(WlnStore *st) {
    for (int i = 0; i < st->nhistory; i++) {
        const WlnHistEntry *h = &st->history[i];
        bool already = false;
        for (int j = 0; j < st->nactive; j++) {
            if (st->active[j].id == h->id) { already = true; break; }
        }
        if (already) continue;

        bool prev_dnd = st->dnd;
        st->dnd = false; /* explicit user restore always shows */
        WlnIncoming in;
        memset(&in, 0, sizeof(in));
        in.replaces_id = h->id;
        in.app_name = h->app_name;
        in.summary = h->summary;
        in.body = h->body;
        in.icon_name = h->icon_name;
        in.usb_dev = h->usb_dev;
        in.urgency = h->urgency;
        in.timeout_ms = -1;
        in.progress = -1;
        in.transient = true; /* already in history */
        if (h->icon_name[0]) in.thumb = wln_thumb_from_path(h->icon_name);
        if (h->usb_dev[0]) {
            snprintf(in.actions[0].key, sizeof(in.actions[0].key), "open");
            snprintf(in.actions[0].label, sizeof(in.actions[0].label), "Open");
            in.nactions = 1;
            in.has_default_action = true;
        }
        bool changed = false;
        wln_store_push(st, &in, &changed);
        st->dnd = prev_dnd;
        return changed;
    }
    return false;
}

bool wln_store_remove_history(WlnStore *st, uint32_t id) {
    for (int i = 0; i < st->nhistory; i++) {
        if (st->history[i].id == id) {
            if (i < st->nhistory - 1) {
                memmove(&st->history[i], &st->history[i + 1],
                        (size_t)(st->nhistory - 1 - i) * sizeof(WlnHistEntry));
            }
            st->nhistory--;
            return true;
        }
    }
    return false;
}

void wln_store_clear_history(WlnStore *st) {
    st->nhistory = 0;
}

void wln_store_set_hover(WlnStore *st, int visible_idx, int64_t now_ms) {
    int nvis = wln_store_visible_count(st);
    for (int i = 0; i < nvis; i++) {
        WlnNotif *n = wln_store_visible_at(st, i);
        if (!n) continue;
        bool want_pause = (i == visible_idx);
        if (want_pause && !n->hover_paused) {
            n->hover_paused = true;
            if (n->expire_mono > 0) {
                n->remain_ms = n->expire_mono - now_ms;
                if (n->remain_ms < 600) n->remain_ms = 600;
            }
        } else if (!want_pause && n->hover_paused) {
            n->hover_paused = false;
            if (n->expire_mono > 0) {
                n->expire_mono = now_ms + (n->remain_ms > 600 ? n->remain_ms : 600);
            }
        }
    }
}

bool wln_store_expire(WlnStore *st, int64_t now_ms) {
    bool changed = false;
    int i = 0;
    while (i < st->nactive) {
        WlnNotif *n = &st->active[i];
        if (n->expire_mono > 0 && !n->hover_paused && now_ms >= n->expire_mono) {
            wln_store_dismiss_idx(st, i, WLN_CLOSE_EXPIRED);
            changed = true;
        } else {
            i++;
        }
    }
    return changed;
}

int64_t wln_store_next_timeout_ms(const WlnStore *st, int64_t now_ms) {
    int64_t earliest = -1;
    for (int i = 0; i < st->nactive; i++) {
        const WlnNotif *n = &st->active[i];
        if (n->expire_mono <= 0 || n->hover_paused) continue;
        int64_t rem = n->expire_mono - now_ms;
        if (rem < 1) rem = 1;
        if (earliest < 0 || rem < earliest) earliest = rem;
    }
    return earliest;
}

int wln_store_visible_count(const WlnStore *st) {
    return st->nactive < WLN_MAX_VISIBLE ? st->nactive : WLN_MAX_VISIBLE;
}

/* Stack order bottom-up: vis_idx 0 = top visible toast, vis_idx (nvis-1) = newest at bottom-right */
WlnNotif *wln_store_visible_at(WlnStore *st, int vis_idx) {
    int nvis = wln_store_visible_count(st);
    if (vis_idx < 0 || vis_idx >= nvis) return NULL;
    return &st->active[nvis - 1 - vis_idx];
}
