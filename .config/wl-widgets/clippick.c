/*
 * clippick — Pure-Wayland Visual Clipboard History Picker built on wl_card.h (0 MB idle)
 *
 * Modeled on wallpick: renders actual thumbnails for copied PNG screenshots alongside crisp
 * text previews, instant type-to-filter, 2-step delete & clear-all confirmation, full keyboard nav.
 */

#include "wl_card.h"
#include <pthread.h>
#include <sys/stat.h>
#include <sys/wait.h>

#define CARD_W    540.0
#define CARD_H    460.0
#define PAD_X     16.0
#define PAD_TOP   14.0
#define PAD_BOT   12.0
#define HDR_H     28.0
#define TEXT_H    36.0
#define IMG_H     66.0
#define THUMB_W   96.0
#define THUMB_H   52.0
#define BTN_SZ    24.0
#define MAX_ITEMS 80
#define MAX_THUMBS 18

typedef struct {
    char id[24];
    char raw_line[256];
    char label[224];
    bool is_img;
    cairo_surface_t *thumb;
    int tw, th;
} ClipItem;

typedef struct {
    ClipItem items[MAX_ITEMS];
    int count;
    int filtered[MAX_ITEMS];
    int fcount;

    char filter[128];
    size_t flen;

    int sel;
    int hov;
    int hov_del;
    int confirm_del;    /* 2-step safe delete on filtered index */
    bool hov_clear;
    bool confirm_clear; /* 2-step safe clear-all */

    double list_y, list_h, scroll_y, max_scroll;
    double item_y[MAX_ITEMS];
    double item_h[MAX_ITEMS];
    double clear_x, clear_y;

    char cache_dir[PATH_MAX];
    pthread_mutex_t mu;
    pthread_t worker;
    bool worker_active;
    volatile bool stop_worker;
    bool worker_done;
    bool thumb_dirty;
} ClipState;

typedef struct {
    const unsigned char *buf;
    size_t len;
    size_t pos;
} PngMem;

static cairo_status_t png_read_mem(void *closure, unsigned char *data, unsigned int length) {
    PngMem *m = (PngMem *)closure;
    if (m->pos + length > m->len) return CAIRO_STATUS_READ_ERROR;
    memcpy(data, m->buf + m->pos, length);
    m->pos += length;
    return CAIRO_STATUS_SUCCESS;
}

static bool contains_icase(const char *hay, const char *needle) {
    if (!needle[0]) return true;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nl) return true;
    }
    return false;
}

static bool load_cached_thumb(const char *cache_dir, ClipItem *it) {
    int dw = (int)THUMB_W * 2, dh = (int)THUMB_H * 2;
    size_t need = (size_t)dw * (size_t)dh * 4;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%.3800s/%s.rgba", cache_dir, it->id);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, dw, dh);
    unsigned char *dst = cairo_image_surface_get_data(surf);
    size_t got = fread(dst, 1, need, f);
    fclose(f);
    if (got != need) { cairo_surface_destroy(surf); return false; }
    cairo_surface_mark_dirty(surf);
    it->thumb = surf;
    it->tw = dw; it->th = dh;
    return true;
}

static cairo_surface_t *decode_png_thumb(const char *cache_dir, const char *id, int *out_w, int *out_h) {
    char cmd[96];
    snprintf(cmd, sizeof(cmd), "cliphist decode %s 2>/dev/null", id);
    FILE *fp = popen(cmd, "r");
    if (!fp) return NULL;

    size_t cap = 65536, len = 0;
    unsigned char *buf = malloc(cap);
    if (!buf) { pclose(fp); return NULL; }
    size_t n;
    while ((n = fread(buf + len, 1, cap - len, fp)) > 0) {
        len += n;
        if (len == cap) {
            if (cap >= 6 * 1024 * 1024) break;
            cap *= 2;
            unsigned char *nb = realloc(buf, cap);
            if (!nb) break;
            buf = nb;
        }
    }
    pclose(fp);

    cairo_surface_t *result = NULL;
    /* Verify PNG signature */
    if (len >= 8 && buf[0] == 0x89 && buf[1] == 'P' && buf[2] == 'N' && buf[3] == 'G') {
        PngMem pm = { buf, len, 0 };
        cairo_surface_t *full = cairo_image_surface_create_from_png_stream(png_read_mem, &pm);
        if (cairo_surface_status(full) == CAIRO_STATUS_SUCCESS) {
            int fw = cairo_image_surface_get_width(full);
            int fh = cairo_image_surface_get_height(full);
            if (fw > 0 && fh > 0) {
                int dw = (int)THUMB_W * 2, dh = (int)THUMB_H * 2;
                cairo_surface_t *scaled = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, dw, dh);
                cairo_t *cr = cairo_create(scaled);
                double sx = (double)dw / (double)fw, sy = (double)dh / (double)fh;
                double sc = sx > sy ? sx : sy; /* cover crop */
                cairo_translate(cr, (dw - fw * sc) * 0.5, (dh - fh * sc) * 0.5);
                cairo_scale(cr, sc, sc);
                cairo_set_source_surface(cr, full, 0, 0);
                cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
                cairo_paint(cr);
                cairo_destroy(cr);
                cairo_surface_flush(scaled);
                if (cache_dir[0]) {
                    char path[PATH_MAX], tmp[PATH_MAX];
                    snprintf(path, sizeof(path), "%.3800s/%s.rgba", cache_dir, id);
                    snprintf(tmp, sizeof(tmp), "%.3800s/%s.tmp", cache_dir, id);
                    FILE *cf = fopen(tmp, "wb");
                    if (cf) {
                        fwrite(cairo_image_surface_get_data(scaled), 1, (size_t)dw * (size_t)dh * 4, cf);
                        fclose(cf);
                        rename(tmp, path);
                    }
                }
                *out_w = dw; *out_h = dh;
                result = scaled;
            }
        }
        cairo_surface_destroy(full);
    }
    free(buf);
    return result;
}

static void *thumb_worker_fn(void *arg) {
    ClipState *s = (ClipState *)arg;
    int decoded = 0;
    for (int i = 0; i < s->count && decoded < MAX_THUMBS && !s->stop_worker; i++) {
        if (!s->items[i].is_img || s->items[i].thumb != NULL) continue;
        if (!strstr(s->items[i].raw_line, "png")) continue;
        int tw = 0, th = 0;
        cairo_surface_t *surf = decode_png_thumb(s->cache_dir, s->items[i].id, &tw, &th);
        decoded++;
        if (surf) {
            pthread_mutex_lock(&s->mu);
            s->items[i].thumb = surf;
            s->items[i].tw = tw;
            s->items[i].th = th;
            s->thumb_dirty = true;
            pthread_mutex_unlock(&s->mu);
        }
    }
    pthread_mutex_lock(&s->mu);
    s->worker_done = true;
    pthread_mutex_unlock(&s->mu);
    return NULL;
}

static void stop_thumb_worker(ClipState *s) {
    if (s->worker_active) {
        s->stop_worker = true;
        pthread_join(s->worker, NULL);
        s->worker_active = false;
    }
    s->stop_worker = false;
    s->worker_done = false;
    s->thumb_dirty = false;
}

static void load_history(WlCard *card, ClipState *s) {
    stop_thumb_worker(s);
    for (int i = 0; i < s->count; i++) {
        if (s->items[i].thumb) { cairo_surface_destroy(s->items[i].thumb); s->items[i].thumb = NULL; }
    }
    s->count = 0;

    FILE *fp = popen("cliphist list 2>/dev/null", "r");
    if (!fp) return;
    char line[512];
    int need_decode = 0;
    while (s->count < MAX_ITEMS && fgets(line, sizeof(line), fp)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        ClipItem *it = &s->items[s->count++];
        memset(it, 0, sizeof(*it));
        snprintf(it->raw_line, sizeof(it->raw_line), "%.255s", line);
        size_t idl = (size_t)(tab - line);
        if (idl >= sizeof(it->id)) idl = sizeof(it->id) - 1;
        memcpy(it->id, line, idl);
        const char *rest = tab + 1;
        while (*rest == ' ') rest++;

        if (strncmp(rest, "[[ binary data ", 15) == 0) {
            it->is_img = true;
            /* Clean display: e.g. "Image · 562 KiB png 1920x1080" */
            char clean[128] = {0};
            const char *p = rest + 15;
            const char *end = strstr(p, " ]]");
            size_t cl = end ? (size_t)(end - p) : strlen(p);
            if (cl >= sizeof(clean)) cl = sizeof(clean) - 1;
            memcpy(clean, p, cl);
            snprintf(it->label, sizeof(it->label), "Image · %s", clean);
            if (strstr(rest, "png")) {
                if (!load_cached_thumb(s->cache_dir, it)) need_decode++;
            }
        } else {
            snprintf(it->label, sizeof(it->label), "%.223s", rest);
        }
    }
    pclose(fp);

    if (need_decode > 0) {
        s->worker_done = false;
        s->stop_worker = false;
        if (pthread_create(&s->worker, NULL, thumb_worker_fn, s) == 0) {
            s->worker_active = true;
            if (card) card->tick_ms = 50;
        }
    }
}

static void rebuild_filter(ClipState *s) {
    s->fcount = 0;
    for (int i = 0; i < s->count; i++) {
        if (contains_icase(s->items[i].label, s->filter)) {
            s->filtered[s->fcount++] = i;
        }
    }
    if (s->fcount == 0) s->sel = -1;
    else if (s->sel < 0 || s->sel >= s->fcount) s->sel = 0;
    s->hov = -1; s->hov_del = -1; s->confirm_del = -1;
    s->scroll_y = 0.0;
}

static void ensure_visible(ClipState *s) {
    if (s->sel < 0 || s->sel >= s->fcount) return;
    double y0 = 0.0;
    for (int i = 0; i < s->sel; i++) {
        y0 += (s->items[s->filtered[i]].is_img ? IMG_H : TEXT_H) + 3.0;
    }
    double ih = s->items[s->filtered[s->sel]].is_img ? IMG_H : TEXT_H;
    if (y0 < s->scroll_y) s->scroll_y = y0;
    else if (y0 + ih > s->scroll_y + s->list_h) s->scroll_y = y0 + ih - s->list_h;
    if (s->scroll_y < 0.0) s->scroll_y = 0.0;
    if (s->scroll_y > s->max_scroll) s->scroll_y = s->max_scroll;
}

static void copy_entry(WlCard *card, ClipState *s, int fidx) {
    if (fidx < 0 || fidx >= s->fcount) return;
    ClipItem *it = &s->items[s->filtered[fidx]];
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "cliphist decode %s | wl-copy", it->id);
    pid_t p = fork();
    if (p == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        execlp("sh", "sh", "-c", cmd, NULL);
        _exit(127);
    }
    wl_card_quit(card);
}

static void delete_entry(WlCard *card, ClipState *s, int fidx) {
    if (fidx < 0 || fidx >= s->fcount) return;
    ClipItem *it = &s->items[s->filtered[fidx]];
    FILE *fp = popen("cliphist delete 2>/dev/null", "w");
    if (fp) {
        fprintf(fp, "%s\n", it->raw_line);
        pclose(fp);
    }
    load_history(card, s);
    rebuild_filter(s);
    wl_card_redraw(card);
}

static void clear_all(WlCard *card, ClipState *s) {
    int rc = system("cliphist wipe 2>/dev/null; wl-copy --clear 2>/dev/null; rm -rf \"$HOME/.cache/clippick\"/*.rgba 2>/dev/null || true");
    (void)rc;
    load_history(card, s);
    rebuild_filter(s);
    s->confirm_clear = false;
    wl_card_redraw(card);
}

static void cb_before_loop(WlCard *card, void *ud) {
    ClipState *s = (ClipState *)ud;
    load_history(card, s);
    rebuild_filter(s);
    s->list_y = PAD_TOP + HDR_H + 14.0;
    s->list_h = CARD_H - s->list_y - PAD_BOT;
    wl_card_set_size(card, CARD_W, CARD_H);
}

static void cb_tick(WlCard *card, void *ud) {
    ClipState *s = (ClipState *)ud;
    pthread_mutex_lock(&s->mu);
    bool dirty = s->thumb_dirty;
    bool done  = s->worker_done;
    s->thumb_dirty = false;
    pthread_mutex_unlock(&s->mu);
    if (dirty) wl_card_redraw(card);
    if (done) card->tick_ms = 0;
}

static void cb_draw(WlCard *card, cairo_t *cr, void *ud) {
    ClipState *s = (ClipState *)ud;
    const WlTheme *t = &card->theme;
    double x = PAD_X, w = card->card_w - 2.0 * PAD_X;
    double hy = PAD_TOP + HDR_H * 0.5 - 2.0;

    /* ---- Header: wallpick-style prompt + filter caret + count + clear btn ---- */
    wl_draw_icon(card, cr, "❯", x + 6.0, hy, 13.0, true, t->accent);
    if (s->flen > 0) {
        double adv = wl_draw_text(card, cr, s->filter, x + 18.0, hy, 12.5, true, t->fg_bright, WL_ALIGN_LEFT);
        wl_set_color(cr, t->accent);
        cairo_rectangle(cr, floor(x + 18.0 + adv + 2.0), floor(hy - 7.0), 1.5, 14.0);
        cairo_fill(cr);
    } else {
        wl_draw_text(card, cr, "Clipboard", x + 18.0, hy, 12.5, true, t->fg_bright, WL_ALIGN_LEFT);
    }

    s->clear_y = hy - BTN_SZ * 0.5;
    if (s->confirm_clear) {
        double cw = 72.0;
        s->clear_x = x + w - cw;
        wl_rounded_rect(cr, s->clear_x, s->clear_y, cw, BTN_SZ, t->inner_radius);
        wl_set_color(cr, t->accent);
        cairo_fill(cr);
        wl_draw_text(card, cr, "clear?", s->clear_x + cw * 0.5, hy, 11.0, true, t->accent_fg, WL_ALIGN_CENTER);
    } else {
        s->clear_x = x + w - BTN_SZ;
        wl_draw_icon_btn(card, cr, "󰆴", s->clear_x, s->clear_y, BTN_SZ, 13.0, s->hov_clear, false);
    }

    char cnt[24];
    snprintf(cnt, sizeof(cnt), "%d/%d", s->fcount, s->count);
    wl_draw_text(card, cr, cnt, s->clear_x - 8.0, hy, 11.0, false, t->muted, WL_ALIGN_RIGHT);
    wl_draw_divider(card, cr, 0, s->list_y - 7.0, 0);

    /* Compute total height */
    double total_h = 0.0;
    for (int i = 0; i < s->fcount; i++) {
        total_h += (s->items[s->filtered[i]].is_img ? IMG_H : TEXT_H) + 3.0;
    }
    s->max_scroll = (total_h > s->list_h) ? (total_h - s->list_h) : 0.0;
    if (s->scroll_y > s->max_scroll) s->scroll_y = s->max_scroll;
    if (s->scroll_y < 0.0) s->scroll_y = 0.0;
    double row_w = (s->max_scroll > 0.5) ? (w - 8.0) : w;

    cairo_save(cr);
    cairo_rectangle(cr, x - 2.0, s->list_y - 2.0, w + 4.0, s->list_h + 4.0);
    cairo_clip(cr);

    if (s->fcount == 0) {
        wl_draw_text(card, cr, s->count == 0 ? "Clipboard is empty" : "No matches",
                     x + w * 0.5, s->list_y + s->list_h * 0.5, 12.0, false, t->muted, WL_ALIGN_CENTER);
    }

    double y = s->list_y - s->scroll_y;
    for (int i = 0; i < s->fcount; i++) {
        ClipItem *it = &s->items[s->filtered[i]];
        double rh = it->is_img ? IMG_H : TEXT_H;
        s->item_y[i] = y;
        s->item_h[i] = rh;

        if (y + rh >= s->list_y - 4.0 && y <= s->list_y + s->list_h + 4.0) {
            bool hot = (s->hov == i || s->sel == i);
            wl_draw_row_bg(card, cr, x, y, row_w, rh, hot);
            double cy = y + rh * 0.5;

            if (it->is_img) {
                double tx = x + 8.0, ty = y + (rh - THUMB_H) * 0.5;
                pthread_mutex_lock(&s->mu);
                cairo_surface_t *th = it->thumb;
                int tw = it->tw, thh = it->th;
                pthread_mutex_unlock(&s->mu);

                if (th) {
                    cairo_save(cr);
                    wl_rounded_rect(cr, tx, ty, THUMB_W, THUMB_H, 5.0);
                    cairo_clip(cr);
                    cairo_translate(cr, tx, ty);
                    cairo_scale(cr, THUMB_W / (double)tw, THUMB_H / (double)thh);
                    cairo_set_source_surface(cr, th, 0, 0);
                    cairo_paint(cr);
                    cairo_restore(cr);
                } else {
                    wl_rounded_rect(cr, tx, ty, THUMB_W, THUMB_H, 5.0);
                    wl_set_color(cr, t->surface);
                    cairo_fill(cr);
                    wl_draw_icon(card, cr, "󰋩", tx + THUMB_W * 0.5, ty + THUMB_H * 0.5, 16.0, false, t->muted);
                }

                wl_rounded_rect(cr, tx + 0.5, ty + 0.5, THUMB_W - 1.0, THUMB_H - 1.0, 5.0);
                wl_set_color(cr, t->border);
                cairo_set_line_width(cr, 1.0);
                cairo_stroke(cr);

                const char *meta = strstr(it->label, "· ");
                if (meta) {
                    const char *detail = meta + strlen("· ");
                    while (*detail == ' ') detail++;
                    wl_draw_text(card, cr, "Image", tx + THUMB_W + 12.0, cy - 8.0, 12.0, hot,
                                 hot ? t->fg_bright : t->fg, WL_ALIGN_LEFT);
                    wl_draw_text_ellipsis(card, cr, detail, tx + THUMB_W + 12.0, cy + 9.0,
                                          row_w - THUMB_W - 76.0, 10.5, false, t->muted);
                } else {
                    wl_draw_text_ellipsis(card, cr, it->label, tx + THUMB_W + 12.0, cy,
                                          row_w - THUMB_W - 76.0, 11.5, hot, hot ? t->fg_bright : t->fg);
                }
            } else {
                wl_draw_text_ellipsis(card, cr, it->label, x + 12.0, cy,
                                      row_w - 64.0, 12.0, false, hot ? t->fg_bright : t->fg);
            }

            /* 2-step delete button on hover */
            if (s->confirm_del == i) {
                double dw = 56.0, dh = 22.0;
                wl_rounded_rect(cr, x + row_w - dw - 6.0, cy - dh * 0.5, dw, dh, 5.0);
                wl_set_color(cr, t->accent);
                cairo_fill(cr);
                wl_draw_text(card, cr, "del?", x + row_w - dw * 0.5 - 6.0, cy, 10.5, true, t->accent_fg, WL_ALIGN_CENTER);
            } else if (s->hov == i) {
                wl_draw_icon(card, cr, "󰅖", x + row_w - 16.0, cy, 13.0, false,
                             (s->hov_del == i) ? t->accent : t->muted);
            }
        }
        y += rh + 3.0;
    }

    cairo_restore(cr);
    wl_draw_scrollbar(card, cr, card->card_w - 6.0, s->list_y, s->list_h, s->scroll_y, s->max_scroll);
}

static bool cb_motion(WlCard *card, double cx, double cy, void *ud) {
    ClipState *s = (ClipState *)ud;
    int oh = s->hov, od = s->hov_del;
    bool oc = s->hov_clear;

    double cw = s->confirm_clear ? 72.0 : BTN_SZ;
    s->hov_clear = (cx >= s->clear_x && cx <= s->clear_x + cw && cy >= s->clear_y && cy <= s->clear_y + BTN_SZ);
    s->hov = -1; s->hov_del = -1;

    if (cy >= s->list_y && cy <= s->list_y + s->list_h && cx >= PAD_X && cx <= card->card_w - PAD_X) {
        double del_x = card->card_w - PAD_X - (s->confirm_del >= 0 ? 64.0 : 28.0);
        for (int i = 0; i < s->fcount; i++) {
            if (cy >= s->item_y[i] && cy <= s->item_y[i] + s->item_h[i]) {
                s->hov = i;
                s->sel = i;
                if (cx >= del_x) s->hov_del = i;
                break;
            }
        }
    }

    if (oh != s->hov || od != s->hov_del || oc != s->hov_clear) wl_card_redraw(card);
    return s->hov >= 0 || s->hov_clear;
}

static void cb_click(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    (void)cx; (void)cy;
    ClipState *s = (ClipState *)ud;
    if (btn != BTN_LEFT) return;

    if (s->hov_clear) {
        if (s->confirm_clear) clear_all(card, s);
        else { s->confirm_clear = true; s->confirm_del = -1; wl_card_redraw(card); }
        return;
    }
    s->confirm_clear = false;

    if (s->hov_del >= 0) {
        if (s->confirm_del == s->hov_del) delete_entry(card, s, s->hov_del);
        else { s->confirm_del = s->hov_del; wl_card_redraw(card); }
        return;
    }
    if (s->hov >= 0) {
        s->confirm_del = -1;
        copy_entry(card, s, s->hov);
    }
}

static void cb_scroll(WlCard *card, double cx, double cy, double dy, void *ud) {
    (void)cx; (void)cy;
    ClipState *s = (ClipState *)ud;
    if (s->max_scroll <= 0.5) return;
    s->scroll_y += dy * 3.0;
    if (s->scroll_y < 0.0) s->scroll_y = 0.0;
    if (s->scroll_y > s->max_scroll) s->scroll_y = s->max_scroll;
    wl_card_redraw(card);
}

static void cb_key(WlCard *card, xkb_keysym_t sym, const char *utf8, bool ctrl, bool shift, void *ud) {
    (void)shift;
    ClipState *s = (ClipState *)ud;
    switch (sym) {
        case XKB_KEY_Escape:
            if (s->flen > 0) { s->filter[0] = '\0'; s->flen = 0; rebuild_filter(s); wl_card_redraw(card); }
            else wl_card_quit(card);
            return;
        case XKB_KEY_Down:
            if (s->fcount > 0) { s->sel = (s->sel + 1) % s->fcount; s->hov = -1; s->confirm_del = -1; ensure_visible(s); wl_card_redraw(card); }
            return;
        case XKB_KEY_Up:
            if (s->fcount > 0) { s->sel = (s->sel <= 0) ? (s->fcount - 1) : (s->sel - 1); s->hov = -1; s->confirm_del = -1; ensure_visible(s); wl_card_redraw(card); }
            return;
        case XKB_KEY_Return:
        case XKB_KEY_KP_Enter:
            if (s->sel >= 0) copy_entry(card, s, s->sel);
            return;
        case XKB_KEY_Delete:
            if (s->sel >= 0) delete_entry(card, s, s->sel);
            return;
        case XKB_KEY_BackSpace:
            if (s->flen > 0) {
                s->flen--;
                while (s->flen > 0 && (((unsigned char)s->filter[s->flen] & 0xc0) == 0x80)) s->flen--;
                s->filter[s->flen] = '\0';
                rebuild_filter(s);
                wl_card_redraw(card);
            }
            return;
        default: break;
    }
    if (!ctrl && utf8[0] && (unsigned char)utf8[0] >= 0x20) {
        size_t ul = strlen(utf8);
        if (s->flen + ul < sizeof(s->filter)) {
            memcpy(s->filter + s->flen, utf8, ul);
            s->flen += ul;
            s->filter[s->flen] = '\0';
            rebuild_filter(s);
            wl_card_redraw(card);
        }
    }
}

int main(int argc, char **argv) {
    double t0 = wl_now_ms();
    bool bench = false;
    for (int i = 1; i < argc; i++) if (strcmp(argv[i], "--bench") == 0) bench = true;

    ClipState s;
    memset(&s, 0, sizeof(s));
    pthread_mutex_init(&s.mu, NULL);
    s.sel = 0; s.hov = -1; s.hov_del = -1; s.confirm_del = -1;
    const char *home = getenv("HOME");
    if (home) {
        char base[PATH_MAX];
        snprintf(base, sizeof(base), "%s/.cache", home);
        mkdir(base, 0700);
        snprintf(s.cache_dir, sizeof(s.cache_dir), "%s/.cache/clippick", home);
        mkdir(s.cache_dir, 0700);
    }

    WlCard card;
    memset(&card, 0, sizeof(card));
    card.app_name   = "clippick";
    card.mode_tag   = "modal";
    card.anchor     = WL_ANCHOR_CENTER;
    card.card_w     = CARD_W;
    card.card_h     = CARD_H;
    card.bench_mode = bench;
    card.t_start_ms = t0;
    card.ud = &s;
    card.cb = (WlCardCallbacks){
        .on_before_loop = cb_before_loop,
        .on_draw        = cb_draw,
        .on_motion      = cb_motion,
        .on_click       = cb_click,
        .on_scroll      = cb_scroll,
        .on_key         = cb_key,
        .on_tick        = cb_tick,
    };

    int rc = wl_card_run(&card);
    stop_thumb_worker(&s);
    for (int i = 0; i < s.count; i++) if (s.items[i].thumb) cairo_surface_destroy(s.items[i].thumb);
    pthread_mutex_destroy(&s.mu);
    return rc;
}
