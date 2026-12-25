/*
 * apppick — Pure-Wayland Void Rose Application Launcher (HyDE Split Art Poster)
 *
 * Zero GTK, zero Qt, 0 MB idle, smooth pixel scrolling matching clippick (Super+V).
 *   - Left 39%: pure edge-to-edge live crop of ~/.local/state/current-wallpaper (cached thumbnail)
 *   - Right 61%: rose prompt + match count, full-bleed hairline, smooth-scrolling list + categories
 *   - XDG .desktop scanner (NoDisplay/Hidden/TryExec/Terminal/Path/field codes) + frecency ranking
 *   - Optional --dmenu [-p "Prompt"] stdin picker mode
 */

#define _GNU_SOURCE
#include "wl_card.h"
#include <jpeglib.h>
#include <strings.h>
#include <sys/stat.h>

#define APP_W      680.0
#define APP_H      422.0
#define WALL_W     264.0
#define HDR_H      46.0
#define LIST_PAD_X 10.0
#define LIST_PAD_T 8.0
#define LIST_PAD_B 10.0
#define ROW_H      34.0
#define ROW_GAP    2.0
#define MAX_APPS   1024
#define MAX_DMENU  16384
#define MAX_FREQ   512

typedef struct {
    char id[128];
    char name[128];
    char generic[96];
    char keywords[192];
    char exec_cmd[512];
    char workdir[256];
    char category[32];
    bool terminal;
    int freq;
} AppEntry;

typedef struct {
    int idx;
    int score;
    int match_pos; /* byte offset in name where contiguous match begins, or -1 */
    int match_len;
} MatchRow;

typedef struct {
    char id[128];
    int count;
} FreqRec;

typedef struct {
    bool dmenu;
    const char *dmenu_prompt;

    AppEntry *apps;
    int napps;
    int cap_apps;

    MatchRow *matches;
    int nmatches;

    FreqRec freqs[MAX_FREQ];
    int nfreqs;

    char query[128];
    size_t qlen;

    /* Selection & smooth scrolling */
    int sel;
    int hov;
    double scroll_y;
    double max_scroll;
    double list_y;
    double list_h;

    /* Pre-cropped wallpaper panel surface (decoded once, cached on disk) */
    cairo_surface_t *wall_panel;
    int wall_panel_scale;
} AppPicker;

/* ---------- Helpers ---------- */

static void trim_ws(char *s) {
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = '\0';
}

static bool has_exe_in_path(const char *cmd) {
    if (!cmd || !cmd[0]) return false;
    if (strchr(cmd, '/')) return access(cmd, X_OK) == 0;
    const char *path = getenv("PATH");
    if (!path) path = "/usr/local/bin:/usr/bin:/bin";
    char copy[1024];
    snprintf(copy, sizeof(copy), "%s", path);
    char *save = NULL;
    for (char *dir = strtok_r(copy, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", dir, cmd);
        if (access(full, X_OK) == 0) return true;
    }
    return false;
}

static void map_category(const char *cats, char *out, size_t sz) {
    out[0] = '\0';
    if (!cats || !cats[0]) return;
    struct { const char *key; const char *label; } map[] = {
        { "WebBrowser",      "Browser"  },
        { "TerminalEmulator","Terminal" },
        { "TextEditor",      "Editor"   },
        { "IDE",             "Editor"   },
        { "Development",     "Dev"      },
        { "Game",            "Game"     },
        { "Emulator",        "Game"     },
        { "FileManager",     "Files"    },
        { "AudioVideo",      "Media"    },
        { "Audio",           "Audio"    },
        { "Video",           "Video"    },
        { "Music",           "Audio"    },
        { "Graphics",        "Graphics" },
        { "Network",         "Network"  },
        { "Chat",            "Chat"     },
        { "InstantMessaging","Chat"     },
        { "Office",          "Office"   },
        { "Settings",        "Settings" },
        { "System",          "System"   },
        { "Utility",         "Utility"  },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strstr(cats, map[i].key)) {
            snprintf(out, sz, "%s", map[i].label);
            return;
        }
    }
}

/* ---------- Wallpaper panel loader + on-disk thumbnail cache ---------- */

static cairo_surface_t *decode_jpeg_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    struct jpeg_decompress_struct ci;
    struct jpeg_error_mgr jerr;
    ci.err = jpeg_std_error(&jerr);
    jpeg_create_decompress(&ci);
    jpeg_stdio_src(&ci, f);
    if (jpeg_read_header(&ci, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&ci);
        fclose(f);
        return NULL;
    }
    ci.out_color_space = JCS_RGB;
    /* Fast 1/2 or 1/4 DCT downscale for large 4K wallpapers */
    if (ci.image_width >= 2000) { ci.scale_num = 1; ci.scale_denom = 2; }
    jpeg_start_decompress(&ci);
    int w = (int)ci.output_width, h = (int)ci.output_height;
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
    unsigned char *dst = cairo_image_surface_get_data(surf);
    int stride = cairo_image_surface_get_stride(surf);
    unsigned char *row = malloc((size_t)w * 3);
    if (!row) {
        cairo_surface_destroy(surf);
        jpeg_destroy_decompress(&ci);
        fclose(f);
        return NULL;
    }
    while ((int)ci.output_scanline < h) {
        int y = (int)ci.output_scanline;
        JSAMPROW rptr[1] = { row };
        jpeg_read_scanlines(&ci, rptr, 1);
        uint32_t *px = (uint32_t *)(dst + (size_t)y * (size_t)stride);
        for (int x = 0; x < w; x++) {
            px[x] = ((uint32_t)row[x * 3] << 16) | ((uint32_t)row[x * 3 + 1] << 8) | (uint32_t)row[x * 3 + 2];
        }
    }
    free(row);
    jpeg_finish_decompress(&ci);
    jpeg_destroy_decompress(&ci);
    fclose(f);
    cairo_surface_mark_dirty(surf);
    return surf;
}

static cairo_surface_t *load_image_any(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    unsigned char magic[4] = {0};
    size_t nr = fread(magic, 1, 4, f);
    fclose(f);
    if (nr < 4) return NULL;
    if (magic[0] == 0x89 && magic[1] == 'P' && magic[2] == 'N' && magic[3] == 'G') {
        cairo_surface_t *s = cairo_image_surface_create_from_png(path);
        if (s && cairo_surface_status(s) == CAIRO_STATUS_SUCCESS) return s;
        if (s) cairo_surface_destroy(s);
        return NULL;
    }
    if (magic[0] == 0xFF && magic[1] == 0xD8) {
        return decode_jpeg_file(path);
    }
    return NULL;
}

static void load_wall_panel(AppPicker *s, int scale_num) {
    if (s->wall_panel && s->wall_panel_scale == scale_num) return;
    if (s->wall_panel) { cairo_surface_destroy(s->wall_panel); s->wall_panel = NULL; }

    const char *home = getenv("HOME");
    if (!home) return;
    char link_path[PATH_MAX], real_path[PATH_MAX];
    snprintf(link_path, sizeof(link_path), "%s/.local/state/current-wallpaper", home);
    if (!realpath(link_path, real_path)) snprintf(real_path, sizeof(real_path), "%s", link_path);

    struct stat st;
    if (stat(real_path, &st) != 0) return;

    int pw = (int)llround(WALL_W * (double)scale_num / 120.0);
    int ph = (int)llround(APP_H  * (double)scale_num / 120.0);
    if (pw < 64) pw = (int)WALL_W;
    if (ph < 64) ph = (int)APP_H;

    /* Fast disk thumbnail cache (~1.5 ms warm launch regardless of 4K wallpaper size) */
    char cdir[PATH_MAX], cpath[PATH_MAX];
    snprintf(cdir, sizeof(cdir), "%s/.cache/wallpick", home);
    mkdir(cdir, 0755);
    unsigned long hval = 5381;
    for (const char *p = real_path; *p; p++) hval = ((hval << 5) + hval) ^ (unsigned char)*p;
    snprintf(cpath, sizeof(cpath), "%.3900s/apppick-%lx-%ld-%lld-%dx%d.png",
             cdir, hval, (long)st.st_mtime, (long long)st.st_size, pw, ph);

    cairo_surface_t *cached = cairo_image_surface_create_from_png(cpath);
    if (cached && cairo_surface_status(cached) == CAIRO_STATUS_SUCCESS &&
        cairo_image_surface_get_width(cached) == pw && cairo_image_surface_get_height(cached) == ph) {
        s->wall_panel = cached;
        s->wall_panel_scale = scale_num;
        return;
    }
    if (cached) cairo_surface_destroy(cached);

    cairo_surface_t *src = load_image_any(real_path);
    if (!src) return;
    int sw = cairo_image_surface_get_width(src);
    int sh = cairo_image_surface_get_height(src);
    if (sw <= 0 || sh <= 0) { cairo_surface_destroy(src); return; }

    cairo_surface_t *dst = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
    cairo_t *cr = cairo_create(dst);
    double sc = fmax((double)pw / (double)sw, (double)ph / (double)sh);
    double dw = sw * sc, dh = sh * sc;
    double ox = (pw - dw) * 0.5;
    double oy = (ph - dh) * 0.45;
    cairo_translate(cr, ox, oy);
    cairo_scale(cr, sc, sc);
    cairo_set_source_surface(cr, src, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(src);

    cairo_surface_write_to_png(dst, cpath);
    s->wall_panel = dst;
    s->wall_panel_scale = scale_num;
}

/* ---------- Frecency persistence ---------- */

static void freq_path(char *out, size_t sz) {
    const char *home = getenv("HOME");
    snprintf(out, sz, "%s/.local/state/apppick-freq.tsv", home ? home : "/tmp");
}

static void load_freqs(AppPicker *s) {
    s->nfreqs = 0;
    char p[PATH_MAX];
    freq_path(p, sizeof(p));
    FILE *f = fopen(p, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f) && s->nfreqs < MAX_FREQ) {
        line[strcspn(line, "\r\n")] = '\0';
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab++ = '\0';
        snprintf(s->freqs[s->nfreqs].id, sizeof(s->freqs[0].id), "%.127s", line);
        s->freqs[s->nfreqs].count = atoi(tab);
        s->nfreqs++;
    }
    fclose(f);
}

static int lookup_freq(const AppPicker *s, const char *id) {
    for (int i = 0; i < s->nfreqs; i++) {
        if (strcmp(s->freqs[i].id, id) == 0) return s->freqs[i].count;
    }
    return 0;
}

static void bump_freq(AppPicker *s, const char *id) {
    if (!id || !id[0]) return;
    bool found = false;
    for (int i = 0; i < s->nfreqs; i++) {
        if (strcmp(s->freqs[i].id, id) == 0) { s->freqs[i].count++; found = true; break; }
    }
    if (!found && s->nfreqs < MAX_FREQ) {
        snprintf(s->freqs[s->nfreqs].id, sizeof(s->freqs[0].id), "%.127s", id);
        s->freqs[s->nfreqs].count = 1;
        s->nfreqs++;
    }
    const char *home = getenv("HOME");
    if (home) {
        char sdir[PATH_MAX];
        snprintf(sdir, sizeof(sdir), "%s/.local/state", home);
        mkdir(sdir, 0755);
    }
    char p[PATH_MAX];
    freq_path(p, sizeof(p));
    FILE *f = fopen(p, "w");
    if (!f) return;
    for (int i = 0; i < s->nfreqs; i++) {
        fprintf(f, "%s\t%d\n", s->freqs[i].id, s->freqs[i].count);
    }
    fclose(f);
}

/* ---------- XDG .desktop & --dmenu loader ---------- */

static void push_app(AppPicker *s, const AppEntry *e) {
    if (s->napps >= s->cap_apps) {
        int ncap = s->cap_apps ? s->cap_apps * 2 : 128;
        int lim = s->dmenu ? MAX_DMENU : MAX_APPS;
        if (ncap > lim) ncap = lim;
        if (s->napps >= ncap) return;
        AppEntry *na = realloc(s->apps, (size_t)ncap * sizeof(AppEntry));
        if (!na) return;
        s->apps = na;
        s->cap_apps = ncap;
    }
    s->apps[s->napps++] = *e;
}

static bool app_id_seen(const AppPicker *s, const char *id) {
    for (int i = 0; i < s->napps; i++) {
        if (strcmp(s->apps[i].id, id) == 0) return true;
    }
    return false;
}

static void parse_desktop_file(AppPicker *s, const char *path, const char *id) {
    if (app_id_seen(s, id)) return;
    FILE *f = fopen(path, "r");
    if (!f) return;

    AppEntry e;
    memset(&e, 0, sizeof(e));
    snprintf(e.id, sizeof(e.id), "%.127s", id);

    bool in_entry = false;
    bool is_app = false, hidden = false, nodisplay = false;
    char try_exec[256] = {0}, cats[256] = {0};
    char line[1024];

    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '#' || line[0] == '\0') continue;
        if (line[0] == '[') {
            if (strcmp(line, "[Desktop Entry]") == 0) in_entry = true;
            else if (in_entry) break;
            continue;
        }
        if (!in_entry) continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq++ = '\0';
        char *k = line, *v = eq;
        trim_ws(k); trim_ws(v);

        if (strcmp(k, "Type") == 0) is_app = (strcmp(v, "Application") == 0);
        else if (strcmp(k, "Hidden") == 0) hidden = (strcasecmp(v, "true") == 0);
        else if (strcmp(k, "NoDisplay") == 0) nodisplay = (strcasecmp(v, "true") == 0);
        else if (strcmp(k, "Terminal") == 0) e.terminal = (strcasecmp(v, "true") == 0);
        else if (strcmp(k, "Name") == 0 && !e.name[0]) snprintf(e.name, sizeof(e.name), "%.127s", v);
        else if (strcmp(k, "GenericName") == 0 && !e.generic[0]) snprintf(e.generic, sizeof(e.generic), "%.95s", v);
        else if (strcmp(k, "Keywords") == 0 && !e.keywords[0]) snprintf(e.keywords, sizeof(e.keywords), "%.191s", v);
        else if (strcmp(k, "Exec") == 0 && !e.exec_cmd[0]) snprintf(e.exec_cmd, sizeof(e.exec_cmd), "%.511s", v);
        else if (strcmp(k, "TryExec") == 0 && !try_exec[0]) snprintf(try_exec, sizeof(try_exec), "%.255s", v);
        else if (strcmp(k, "Path") == 0 && !e.workdir[0]) snprintf(e.workdir, sizeof(e.workdir), "%.255s", v);
        else if (strcmp(k, "Categories") == 0 && !cats[0]) snprintf(cats, sizeof(cats), "%.255s", v);
    }
    fclose(f);

    if (!is_app || hidden || nodisplay || !e.name[0] || !e.exec_cmd[0]) return;
    if (try_exec[0] && !has_exe_in_path(try_exec)) return;

    map_category(cats, e.category, sizeof(e.category));
    e.freq = lookup_freq(s, e.id);
    push_app(s, &e);
}

static void scan_desktop_dir(AppPicker *s, const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        size_t n = strlen(de->d_name);
        if (n < 9 || strcmp(de->d_name + n - 8, ".desktop") != 0) continue;
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
        parse_desktop_file(s, full, de->d_name);
    }
    closedir(d);
}

static void load_entries(AppPicker *s) {
    if (s->dmenu) {
        char line[512];
        while (fgets(line, sizeof(line), stdin)) {
            line[strcspn(line, "\r\n")] = '\0';
            if (!line[0]) continue;
            AppEntry e;
            memset(&e, 0, sizeof(e));
            snprintf(e.name, sizeof(e.name), "%.127s", line);
            snprintf(e.exec_cmd, sizeof(e.exec_cmd), "%.511s", line);
            push_app(s, &e);
        }
        return;
    }

    load_freqs(s);
    const char *home = getenv("HOME");
    if (home) {
        char udir[PATH_MAX];
        snprintf(udir, sizeof(udir), "%s/.local/share/applications", home);
        scan_desktop_dir(s, udir);
        snprintf(udir, sizeof(udir), "%s/.local/share/flatpak/exports/share/applications", home);
        scan_desktop_dir(s, udir);
    }
    scan_desktop_dir(s, "/usr/local/share/applications");
    scan_desktop_dir(s, "/usr/share/applications");
    scan_desktop_dir(s, "/var/lib/flatpak/exports/share/applications");
}

/* ---------- Fuzzy / substring matching & frecency sort ---------- */

static const char *strcasestr_local(const char *hay, const char *needle) {
    if (!needle[0]) return hay;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nlen) return p;
    }
    return NULL;
}

static bool subseq_match(const char *hay, const char *needle, int *bonus_out) {
    const char *h = hay, *n = needle;
    int bonus = 0, streak = 0;
    while (*h && *n) {
        if (tolower((unsigned char)*h) == tolower((unsigned char)*n)) {
            if (h == hay || h[-1] == ' ' || h[-1] == '-' || h[-1] == '_' || h[-1] == '/') bonus += 18;
            streak++;
            bonus += streak * 4;
            n++;
        } else {
            streak = 0;
        }
        h++;
    }
    if (*n != '\0') return false;
    if (bonus_out) *bonus_out = bonus;
    return true;
}

static const AppPicker *g_sort_ctx = NULL;
static int cmp_match_row(const void *pa, const void *pb) {
    const MatchRow *a = (const MatchRow *)pa;
    const MatchRow *b = (const MatchRow *)pb;
    if (a->score != b->score) return (b->score > a->score) ? 1 : -1;
    const AppEntry *ea = &g_sort_ctx->apps[a->idx];
    const AppEntry *eb = &g_sort_ctx->apps[b->idx];
    if (ea->freq != eb->freq) return (eb->freq > ea->freq) ? 1 : -1;
    return strcasecmp(ea->name, eb->name);
}

static void refilter(AppPicker *s) {
    if (!s->matches && s->napps > 0) {
        s->matches = calloc((size_t)s->napps, sizeof(MatchRow));
    }
    s->nmatches = 0;
    if (!s->matches || s->napps == 0) return;

    int qlen = (int)s->qlen;
    for (int i = 0; i < s->napps; i++) {
        const AppEntry *e = &s->apps[i];
        int score = 0, mpos = -1, mlen = 0;
        if (qlen == 0) {
            score = e->freq * 50;
        } else {
            const char *hit = strcasestr_local(e->name, s->query);
            if (hit) {
                mpos = (int)(hit - e->name);
                mlen = qlen;
                if (mpos == 0) score = 1000 + e->freq * 20;
                else if (e->name[mpos - 1] == ' ' || e->name[mpos - 1] == '-') score = 820 + e->freq * 15;
                else score = 680 + e->freq * 10;
            } else if (e->generic[0] && strcasestr_local(e->generic, s->query)) {
                score = 450 + e->freq * 8;
            } else if (e->exec_cmd[0] && strcasestr_local(e->exec_cmd, s->query)) {
                score = 420 + e->freq * 8;
            } else if (e->keywords[0] && strcasestr_local(e->keywords, s->query)) {
                score = 360 + e->freq * 6;
            } else {
                int bonus = 0;
                if (subseq_match(e->name, s->query, &bonus)) {
                    score = 200 + bonus + e->freq * 5;
                } else {
                    continue;
                }
            }
        }
        s->matches[s->nmatches++] = (MatchRow){ .idx = i, .score = score, .match_pos = mpos, .match_len = mlen };
    }

    g_sort_ctx = s;
    qsort(s->matches, (size_t)s->nmatches, sizeof(MatchRow), cmp_match_row);

    s->sel = (s->nmatches > 0) ? 0 : -1;
    s->hov = -1;
    s->scroll_y = 0.0;
    double content_h = s->nmatches * (ROW_H + ROW_GAP);
    s->max_scroll = (content_h > s->list_h) ? (content_h - s->list_h) : 0.0;
}

static void ensure_sel_visible(AppPicker *s) {
    if (s->sel < 0 || s->sel >= s->nmatches) return;
    double y0 = s->sel * (ROW_H + ROW_GAP);
    double y1 = y0 + ROW_H;
    if (y0 < s->scroll_y) s->scroll_y = y0;
    else if (y1 > s->scroll_y + s->list_h) s->scroll_y = y1 - s->list_h;
    if (s->scroll_y < 0.0) s->scroll_y = 0.0;
    if (s->scroll_y > s->max_scroll) s->scroll_y = s->max_scroll;
}

/* ---------- Execution (strips XDG %f/%u/%i/%c/%k field codes) ---------- */

static void launch_app(WlCard *card, AppPicker *s, int match_idx) {
    if (match_idx < 0 || match_idx >= s->nmatches) return;
    const AppEntry *e = &s->apps[s->matches[match_idx].idx];

    if (s->dmenu) {
        printf("%s\n", e->exec_cmd);
        fflush(stdout);
        wl_card_quit(card);
        return;
    }

    bump_freq(s, e->id);

    /* Strip XDG desktop entry field codes */
    char clean[512];
    size_t j = 0;
    for (size_t i = 0; e->exec_cmd[i] && j + 2 < sizeof(clean); i++) {
        if (e->exec_cmd[i] == '%' && e->exec_cmd[i + 1]) {
            char c = e->exec_cmd[i + 1];
            if (c == '%') { clean[j++] = '%'; i++; continue; }
            if (strchr("fFuUdDnNickvm", c)) { i++; continue; }
        }
        clean[j++] = e->exec_cmd[i];
    }
    clean[j] = '\0';
    trim_ws(clean);
    if (!clean[0]) { wl_card_quit(card); return; }

    pid_t p1 = fork();
    if (p1 == 0) {
        setsid();
        if (e->workdir[0]) { int rc = chdir(e->workdir); (void)rc; }
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        pid_t p2 = fork();
        if (p2 == 0) {
            if (e->terminal) {
                char wrapped[640];
                snprintf(wrapped, sizeof(wrapped), "foot -e sh -c %s", "");
                (void)wrapped;
                execlp("foot", "foot", "-e", "sh", "-c", clean, NULL);
            } else {
                execlp("sh", "sh", "-c", clean, NULL);
            }
            _exit(127);
        }
        _exit(0);
    }
    wl_card_quit(card);
}

/* ---------- Drawing (Concept 1: HyDE Split Art Poster — pure wallpaper side) ---------- */

static void draw_name_with_match(WlCard *card, cairo_t *cr, const char *name,
                                 int mpos, int mlen, double x, double cy,
                                 double max_w, bool active) {
    const WlTheme *t = &card->theme;
    WlColor base_col = active ? t->fg_bright : t->fg;

    if (mpos < 0 || mlen <= 0) {
        wl_draw_text_ellipsis(card, cr, name, x, cy, max_w, 12.0, active, base_col);
        return;
    }

    cairo_save(cr);
    cairo_rectangle(cr, x, cy - 12.0, max_w, 24.0);
    cairo_clip(cr);

    double cur_x = x;
    if (mpos > 0) {
        char pre[128];
        int n = mpos < (int)sizeof(pre) - 1 ? mpos : (int)sizeof(pre) - 1;
        memcpy(pre, name, (size_t)n);
        pre[n] = '\0';
        cur_x += wl_draw_text(card, cr, pre, cur_x, cy, 12.0, active, base_col, WL_ALIGN_LEFT);
    }
    char mid[128];
    int mn = mlen < (int)sizeof(mid) - 1 ? mlen : (int)sizeof(mid) - 1;
    memcpy(mid, name + mpos, (size_t)mn);
    mid[mn] = '\0';
    cur_x += wl_draw_text(card, cr, mid, cur_x, cy, 12.0, true, t->accent, WL_ALIGN_LEFT);

    const char *rest = name + mpos + mn;
    if (*rest) {
        wl_draw_text(card, cr, rest, cur_x, cy, 12.0, active, base_col, WL_ALIGN_LEFT);
    }
    cairo_restore(cr);
}

static void cb_draw(WlCard *card, cairo_t *cr, void *ud) {
    AppPicker *s = (AppPicker *)ud;
    const WlTheme *t = &card->theme;
    double rad = wl_card_radius(card);

    /* Ensure wallpaper thumbnail matches active fractional scale */
    load_wall_panel(s, (int)card->scale_num);

    /* ---- Left 39%: pure edge-to-edge live wallpaper art (clipped inside card radius) ---- */
    if (s->wall_panel) {
        cairo_save(cr);
        wl_rounded_rect(cr, 1.0, 1.0, card->card_w - 2.0, card->card_h - 2.0, rad > 1.0 ? rad - 1.0 : rad);
        cairo_clip(cr);
        cairo_rectangle(cr, 1.0, 1.0, WALL_W - 1.0, card->card_h - 2.0);
        cairo_clip(cr);

        int pw = cairo_image_surface_get_width(s->wall_panel);
        int ph = cairo_image_surface_get_height(s->wall_panel);
        cairo_scale(cr, WALL_W / (double)pw, card->card_h / (double)ph);
        cairo_set_source_surface(cr, s->wall_panel, 0.0, 0.0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
        cairo_paint(cr);
        cairo_restore(cr);
    }

    /* Crisp 1px vertical hairline divider between wallpaper and command pane */
    cairo_move_to(cr, floor(WALL_W) + 0.5, 1.0);
    cairo_line_to(cr, floor(WALL_W) + 0.5, card->card_h - 1.0);
    wl_set_color(cr, t->border);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    /* ---- Right 61%: Search Header + Smooth List ---- */
    double rx = WALL_W;
    double rw = card->card_w - WALL_W;
    double hy = HDR_H * 0.5;

    double px = rx + 16.0;
    if (s->dmenu && s->dmenu_prompt && s->dmenu_prompt[0]) {
        px += wl_draw_text(card, cr, s->dmenu_prompt, px, hy, 12.0, true, t->accent, WL_ALIGN_LEFT) + 8.0;
    } else {
        wl_draw_icon(card, cr, "❯", px + 3.0, hy, 12.0, true, t->accent);
        px += 16.0;
    }

    char cnt[32];
    snprintf(cnt, sizeof(cnt), "%d/%d", s->nmatches, s->napps);
    double cnt_w = wl_draw_text(card, cr, cnt, card->card_w - 16.0, hy, 10.5, false, t->muted, WL_ALIGN_RIGHT);

    double max_qw = (card->card_w - 16.0 - cnt_w - 12.0) - px;
    double adv = 0.0;
    if (s->qlen > 0) {
        cairo_save(cr);
        cairo_rectangle(cr, px, 6.0, max_qw, HDR_H - 12.0);
        cairo_clip(cr);
        adv = wl_draw_text(card, cr, s->query, px, hy, 12.5, false, t->fg_bright, WL_ALIGN_LEFT);
        cairo_restore(cr);
    }
    double caret_x = px + (adv > max_qw ? max_qw : adv) + 1.5;
    wl_set_color(cr, t->fg_bright);
    cairo_rectangle(cr, floor(caret_x), floor(hy - 7.0), 1.5, 14.0);
    cairo_fill(cr);

    /* Full-bleed horizontal hairline across right pane */
    cairo_move_to(cr, floor(WALL_W) + 1.0, floor(HDR_H) + 0.5);
    cairo_line_to(cr, card->card_w - 1.0, floor(HDR_H) + 0.5);
    wl_set_color(cr, t->border);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    /* Smooth-scrolling list with 8px scrollbar gutter */
    double row_x = rx + LIST_PAD_X;
    double row_w = (s->max_scroll > 0.5) ? (rw - 2.0 * LIST_PAD_X - 8.0) : (rw - 2.0 * LIST_PAD_X);

    cairo_save(cr);
    cairo_rectangle(cr, rx + 1.0, s->list_y, rw - 2.0, s->list_h);
    cairo_clip(cr);

    if (s->nmatches == 0) {
        wl_draw_text(card, cr, "No matches", row_x + 12.0, s->list_y + 22.0, 12.0, false, t->muted, WL_ALIGN_LEFT);
    } else {
        int active_i = (s->hov >= 0) ? s->hov : s->sel;
        int first = (int)floor(s->scroll_y / (ROW_H + ROW_GAP));
        if (first < 0) first = 0;
        int last = (int)ceil((s->scroll_y + s->list_h) / (ROW_H + ROW_GAP)) + 1;
        if (last > s->nmatches) last = s->nmatches;

        for (int i = first; i < last; i++) {
            double ry = s->list_y + i * (ROW_H + ROW_GAP) - s->scroll_y;
            bool hot = (i == active_i);
            wl_draw_row_bg(card, cr, row_x, ry, row_w, ROW_H, hot);
            double cy = ry + ROW_H * 0.5;

            const MatchRow *mr = &s->matches[i];
            const AppEntry *e = &s->apps[mr->idx];

            double cat_w = 0.0;
            if (e->category[0]) {
                cat_w = wl_draw_text(card, cr, e->category, row_x + row_w - 10.0, cy, 10.0, false, t->muted, WL_ALIGN_RIGHT) + 14.0;
            }
            double name_max_w = row_w - 22.0 - cat_w;
            if (name_max_w < 40.0) name_max_w = 40.0;
            draw_name_with_match(card, cr, e->name, mr->match_pos, mr->match_len,
                                 row_x + 12.0, cy, name_max_w, hot);
        }
    }

    cairo_restore(cr);
    wl_draw_scrollbar(card, cr, card->card_w - 6.0, s->list_y + 2.0, s->list_h - 4.0, s->scroll_y, s->max_scroll);
}

/* ---------- Input ---------- */

static bool cb_motion(WlCard *card, double cx, double cy, void *ud) {
    AppPicker *s = (AppPicker *)ud;
    int prev = s->hov;
    s->hov = -1;
    if (cx >= WALL_W + LIST_PAD_X && cx <= card->card_w - LIST_PAD_X &&
        cy >= s->list_y && cy <= s->list_y + s->list_h) {
        int idx = (int)floor((cy - s->list_y + s->scroll_y) / (ROW_H + ROW_GAP));
        if (idx >= 0 && idx < s->nmatches) {
            s->hov = idx;
            s->sel = idx;
        }
    }
    if (prev != s->hov) wl_card_redraw(card);
    return s->hov >= 0;
}

static void cb_click(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    (void)cx; (void)cy;
    AppPicker *s = (AppPicker *)ud;
    if (btn != BTN_LEFT) return;
    if (s->hov >= 0 && s->hov < s->nmatches) {
        launch_app(card, s, s->hov);
    }
}

static void cb_scroll(WlCard *card, double cx, double cy, double dy, void *ud) {
    (void)cx; (void)cy;
    AppPicker *s = (AppPicker *)ud;
    if (s->max_scroll <= 0.5) return;
    s->scroll_y += dy * 2.6;
    if (s->scroll_y < 0.0) s->scroll_y = 0.0;
    if (s->scroll_y > s->max_scroll) s->scroll_y = s->max_scroll;
    wl_card_redraw(card);
}

static void cb_key(WlCard *card, xkb_keysym_t sym, const char *utf8, bool ctrl, bool shift, void *ud) {
    AppPicker *s = (AppPicker *)ud;
    switch (sym) {
        case XKB_KEY_Escape:
            wl_card_quit(card);
            return;
        case XKB_KEY_Return:
        case XKB_KEY_KP_Enter:
            if (s->sel >= 0 && s->sel < s->nmatches) launch_app(card, s, s->sel);
            return;
        case XKB_KEY_Down:
        case XKB_KEY_Tab:
            if (s->nmatches > 0) {
                s->sel = (s->sel + 1) % s->nmatches;
                s->hov = -1;
                ensure_sel_visible(s);
                wl_card_redraw(card);
            }
            return;
        case XKB_KEY_Up:
        case XKB_KEY_ISO_Left_Tab:
            if (s->nmatches > 0) {
                s->sel = (s->sel <= 0) ? (s->nmatches - 1) : (s->sel - 1);
                s->hov = -1;
                ensure_sel_visible(s);
                wl_card_redraw(card);
            }
            return;
        case XKB_KEY_Page_Down:
            if (s->nmatches > 0) {
                s->sel += 8;
                if (s->sel >= s->nmatches) s->sel = s->nmatches - 1;
                s->hov = -1;
                ensure_sel_visible(s);
                wl_card_redraw(card);
            }
            return;
        case XKB_KEY_Page_Up:
            if (s->nmatches > 0) {
                s->sel -= 8;
                if (s->sel < 0) s->sel = 0;
                s->hov = -1;
                ensure_sel_visible(s);
                wl_card_redraw(card);
            }
            return;
        case XKB_KEY_BackSpace:
            if (ctrl) {
                s->qlen = 0; s->query[0] = '\0';
            } else if (s->qlen > 0) {
                s->qlen--;
                while (s->qlen > 0 && (((unsigned char)s->query[s->qlen] & 0xc0) == 0x80)) s->qlen--;
                s->query[s->qlen] = '\0';
            }
            refilter(s);
            wl_card_redraw(card);
            return;
        default:
            break;
    }

    if (ctrl) {
        if (sym == XKB_KEY_j || sym == XKB_KEY_n) {
            if (s->nmatches > 0) { s->sel = (s->sel + 1) % s->nmatches; s->hov = -1; ensure_sel_visible(s); wl_card_redraw(card); }
        } else if (sym == XKB_KEY_k || sym == XKB_KEY_p) {
            if (s->nmatches > 0) { s->sel = (s->sel <= 0) ? (s->nmatches - 1) : (s->sel - 1); s->hov = -1; ensure_sel_visible(s); wl_card_redraw(card); }
        } else if (sym == XKB_KEY_u || sym == XKB_KEY_w) {
            s->qlen = 0; s->query[0] = '\0'; refilter(s); wl_card_redraw(card);
        } else if (sym == XKB_KEY_c || sym == XKB_KEY_g) {
            wl_card_quit(card);
        }
        return;
    }
    (void)shift;

    if (utf8 && utf8[0] && (unsigned char)utf8[0] >= 0x20) {
        size_t n = strlen(utf8);
        if (s->qlen + n < sizeof(s->query)) {
            memcpy(s->query + s->qlen, utf8, n);
            s->qlen += n;
            s->query[s->qlen] = '\0';
            refilter(s);
            wl_card_redraw(card);
        }
    }
}

static void cb_before_loop(WlCard *card, void *ud) {
    AppPicker *s = (AppPicker *)ud;
    s->list_y = HDR_H + LIST_PAD_T;
    s->list_h = APP_H - s->list_y - LIST_PAD_B;
    load_entries(s);
    refilter(s);
    wl_card_set_size(card, APP_W, APP_H);
}

int main(int argc, char **argv) {
    double t0 = wl_now_ms();
    bool bench = false;
    AppPicker s;
    memset(&s, 0, sizeof(s));
    s.sel = -1;
    s.hov = -1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--bench") == 0) bench = true;
        else if (strcmp(argv[i], "--dmenu") == 0) s.dmenu = true;
        else if ((strcmp(argv[i], "-p") == 0 || strcmp(argv[i], "--prompt") == 0) && i + 1 < argc) {
            s.dmenu_prompt = argv[++i];
        }
    }

    WlCard card;
    memset(&card, 0, sizeof(card));
    card.app_name   = "apppick";
    card.mode_tag   = s.dmenu ? "dmenu" : "launcher";
    card.anchor     = WL_ANCHOR_CENTER;
    card.card_w     = APP_W;
    card.card_h     = APP_H;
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
    };

    int rc = wl_card_run(&card);
    if (s.wall_panel) cairo_surface_destroy(s.wall_panel);
    free(s.apps);
    free(s.matches);
    return rc;
}
