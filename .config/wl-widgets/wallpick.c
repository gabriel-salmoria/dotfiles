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

static void apply_wallpaper(WallState *s, size_t idx) {
    if (idx >= s->count) return;
    const char *path = s->items[idx].path;
    for (size_t i = 0; i < s->count; i++) s->items[i].is_current = (i == idx);

    char tmp_link[PATH_MAX + 32];
    int ln = snprintf(tmp_link, sizeof(tmp_link), "%s.tmp.%d", s->state_link, (int)getpid());
    if (ln > 0 && (size_t)ln < sizeof(tmp_link)) {
        unlink(tmp_link);
        if (symlink(path, tmp_link) == 0) rename(tmp_link, s->state_link);
    }

    pid_t old_pids[32];
    size_t old_n = 0;
    collect_swaybg_pids(old_pids, 32, &old_n);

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
            char *argv[] = {"swaybg", "-m", "fill", "-i", (char *)path, NULL};
            execvp("swaybg", argv);
            _exit(127);
        }
        if (old_n > 0) {
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 180000000L };
            nanosleep(&ts, NULL);
            for (size_t i = 0; i < old_n; i++) kill(old_pids[i], SIGTERM);
        }
        _exit(0);
    } else if (p1 > 0) {
        waitpid(p1, NULL, WNOHANG);
    }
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
        apply_wallpaper(s, s->filtered[hit]);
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
                apply_wallpaper(s, s->filtered[s->selected]);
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
            apply_wallpaper(s, s->filtered[pick]);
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
    const char *dir_arg = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--warm") == 0) warm_only = true;
        else if (strcmp(argv[i], "--bench") == 0) bench = true;
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: wallpick [--warm|--bench] [WALLPAPER_DIR]\n"); return 0;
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

    if (warm_only) {
        scan_wallpapers(&s);
        load_all_thumbs(&s);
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
