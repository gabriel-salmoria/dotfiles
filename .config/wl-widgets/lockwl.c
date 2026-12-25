/*
 * lockwl — Pure-Wayland Void Rose screen locker (ext-session-lock-v1 + PAM + Cairo/FreeType)
 *
 * Zero GTK, zero Qt, 0 MiB idle when unlocked.
 * Reads semantic tokens from ~/.config/wl-widgets/theme.conf and optional defaults from
 * ~/.config/wl-widgets/lock.conf (style = 1|2|3, background = wallpaper|solid).
 *
 * Styles:
 *   1 — Center Minimal : large centered clock + date, sleek password bar, slim bottom media strip
 *   2 — Swiss Left     : asymmetric left-column clock + password + media, ~70% open wallpaper
 *   3 — Obsidian Card  : single Void Rose cockpit card (clock + password + media inside 1px frame)
 *
 * Modes:
 *   lockwl [--style 1|2|3] [--solid|--wallpaper] [-f]
 *   lockwl --preview [--style 1|2|3] [--solid|--wallpaper]
 *       (safe fullscreen layer-shell preview: Tab/F1-F3 switches style, F4 toggles bg, Esc closes)
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <cairo-ft.h>
#include <cairo.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <jpeglib.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <security/pam_appl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>

#include "ext-session-lock-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#define MAX_OUTS 8
#define BTN_SZ   24.0

typedef struct { double r, g, b, a; } Color;

typedef struct {
    Color bg, surface, surface_hover, border, border_hover;
    Color fg, fg_bright, muted, accent, accent_fg, warn;
    double radius, inner_radius;
    char font_regular[PATH_MAX];
    char font_bold[PATH_MAX];
} Theme;

typedef struct {
    struct wl_buffer *wl_buf;
    void *data;
    size_t size;
    int width, height;
    bool busy;
} ShmBuf;

typedef struct LockApp LockApp;

typedef struct {
    LockApp *app;
    uint32_t wl_name;
    struct wl_output *wl_out;
    struct wl_surface *surface;
    struct ext_session_lock_surface_v1 *lock_surf;
    struct zwlr_layer_surface_v1 *layer_surf;
    struct wp_viewport *viewport;
    struct wp_fractional_scale_v1 *frac_scale;
    ShmBuf bufs[2];
    int logical_w, logical_h;
    uint32_t scale_num;
    bool configured;
    bool primary;
    cairo_surface_t *bg_cache;
    int bg_pw, bg_ph;
} LockOut;

typedef struct {
    char instance[64];
    char status[20];
    char title[128];
    char artist[96];
    bool valid;
} MediaInfo;

struct LockApp {
    bool preview;
    bool fork_on_lock;
    int ready_pipe_fd;
    int style;       /* 1, 2, 3 */
    bool solid_bg;   /* false = dimmed wallpaper, true = pure OLED bg */

    Theme theme;
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct ext_session_lock_manager_v1 *lock_mgr;
    struct ext_session_lock_v1 *lock;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct wp_viewporter *viewporter;
    struct wp_fractional_scale_manager_v1 *frac_mgr;

    struct wl_pointer *pointer;
    struct wl_keyboard *keyboard;
    struct wl_surface *cursor_surface;
    struct wl_cursor_theme *cursor_theme;
    struct wl_cursor *cursor_default;
    struct wl_cursor *cursor_pointer;
    uint32_t pointer_enter_serial;
    bool cursor_is_pointer;

    struct xkb_context *xkb_ctx;
    struct xkb_keymap *xkb_keymap;
    struct xkb_state *xkb_state;

    FT_Library ft_lib;
    FT_Face ft_bold, ft_reg;
    cairo_font_face_t *font_bold, *font_reg;

    cairo_surface_t *wall_src;
    LockOut outs[MAX_OUTS];
    int nouts;
    LockOut *pointer_out;

    bool locked;
    bool running;
    bool needs_redraw;
    int wake_pipe[2];

    /* Auth state */
    char username[64];
    char pass_buf[256];
    size_t pass_len;
    pthread_mutex_t mu;
    bool verifying;
    int auth_result; /* 0=none, 1=ok, -1=fail */
    int failed_attempts;
    double err_until_ms;
    char err_text[64];

    /* Live indicators */
    bool caps_on;
    char layout_tag[16];
    char bat_icon[8];
    char bat_text[16];
    MediaInfo media;
    double last_status_ms;
    int last_minute;

    /* Interactive media buttons (primary output coords) */
    double pointer_x, pointer_y;
    double m_prev_x, m_play_x, m_next_x, m_btn_y;
    int hov_media; /* 0=none, 1=back10, 2=play, 3=fwd10 */
};

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static void wake_main(LockApp *a) {
    char c = 1;
    if (a->wake_pipe[1] >= 0) { ssize_t r = write(a->wake_pipe[1], &c, 1); (void)r; }
}

static void run_bg(char *const argv[]) {
    pid_t p = fork();
    if (p == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        execvp(argv[0], argv);
        _exit(127);
    } else if (p > 0) waitpid(p, NULL, WNOHANG);
}

/* ---------- Theme & config ---------- */

static bool parse_hex(const char *s, Color *out) {
    if (!s) return false;
    while (*s && isspace((unsigned char)*s)) s++;
    if (*s == '#') s++;
    size_t l = 0;
    while (s[l] && isxdigit((unsigned char)s[l])) l++;
    if (l != 6 && l != 8) return false;
    unsigned int v = (unsigned int)strtoul(s, NULL, 16);
    if (l == 6) {
        out->r = ((v >> 16) & 0xff) / 255.0;
        out->g = ((v >> 8) & 0xff) / 255.0;
        out->b = (v & 0xff) / 255.0;
        out->a = 1.0;
    } else {
        out->r = ((v >> 24) & 0xff) / 255.0;
        out->g = ((v >> 16) & 0xff) / 255.0;
        out->b = ((v >> 8) & 0xff) / 255.0;
        out->a = (v & 0xff) / 255.0;
    }
    return true;
}

static void load_theme(Theme *t) {
    parse_hex("#09090b", &t->bg);
    parse_hex("#141417", &t->surface);
    parse_hex("#1c1c22", &t->surface_hover);
    parse_hex("#27272a", &t->border);
    parse_hex("#e4e4e7", &t->border_hover);
    parse_hex("#e4e4e7", &t->fg);
    parse_hex("#fafafa", &t->fg_bright);
    parse_hex("#71717a", &t->muted);
    parse_hex("#f472b6", &t->accent);
    parse_hex("#09090b", &t->accent_fg);
    parse_hex("#fde68a", &t->warn);
    t->radius = 12.0;
    t->inner_radius = 6.0;
    snprintf(t->font_regular, sizeof(t->font_regular), "/usr/share/fonts/TTF/JetBrainsMonoNerdFont-Medium.ttf");
    snprintf(t->font_bold, sizeof(t->font_bold), "/usr/share/fonts/TTF/JetBrainsMonoNerdFont-SemiBold.ttf");

    const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    char path[PATH_MAX];
    if (xdg && xdg[0]) snprintf(path, sizeof(path), "%s/wl-widgets/theme.conf", xdg);
    else if (home && home[0]) snprintf(path, sizeof(path), "%s/.config/wl-widgets/theme.conf", home);
    else return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p || *p == '#' || *p == ';') continue;
        char *eq = strchr(p, '='); if (!eq) continue; *eq = '\0';
        char *k = p, *v = eq + 1;
        char *ke = k + strlen(k); while (ke > k && isspace((unsigned char)ke[-1])) *--ke = '\0';
        while (*v && isspace((unsigned char)*v)) v++;
        char *ve = v + strlen(v); while (ve > v && isspace((unsigned char)ve[-1])) *--ve = '\0';
        if (strcmp(k, "bg") == 0) parse_hex(v, &t->bg);
        else if (strcmp(k, "surface") == 0) parse_hex(v, &t->surface);
        else if (strcmp(k, "surface_hover") == 0) parse_hex(v, &t->surface_hover);
        else if (strcmp(k, "border") == 0) parse_hex(v, &t->border);
        else if (strcmp(k, "border_hover") == 0) parse_hex(v, &t->border_hover);
        else if (strcmp(k, "fg") == 0) parse_hex(v, &t->fg);
        else if (strcmp(k, "fg_bright") == 0) parse_hex(v, &t->fg_bright);
        else if (strcmp(k, "muted") == 0) parse_hex(v, &t->muted);
        else if (strcmp(k, "accent") == 0) parse_hex(v, &t->accent);
        else if (strcmp(k, "accent_fg") == 0) parse_hex(v, &t->accent_fg);
        else if (strcmp(k, "warn") == 0) parse_hex(v, &t->warn);
        else if (strcmp(k, "radius") == 0) t->radius = atof(v);
        else if (strcmp(k, "inner_radius") == 0) t->inner_radius = atof(v);
        else if (strcmp(k, "font_regular") == 0) snprintf(t->font_regular, sizeof(t->font_regular), "%s", v);
        else if (strcmp(k, "font_bold") == 0) snprintf(t->font_bold, sizeof(t->font_bold), "%s", v);
    }
    fclose(f);
}

static void load_lock_conf(LockApp *a) {
    const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    char path[PATH_MAX];
    if (xdg && xdg[0]) snprintf(path, sizeof(path), "%s/wl-widgets/lock.conf", xdg);
    else if (home && home[0]) snprintf(path, sizeof(path), "%s/.config/wl-widgets/lock.conf", home);
    else return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p || *p == '#') continue;
        char *eq = strchr(p, '='); if (!eq) continue; *eq = '\0';
        char *k = p, *v = eq + 1;
        char *ke = k + strlen(k); while (ke > k && isspace((unsigned char)ke[-1])) *--ke = '\0';
        while (*v && isspace((unsigned char)*v)) v++;
        char *ve = v + strlen(v); while (ve > v && isspace((unsigned char)ve[-1])) *--ve = '\0';
        if (strcmp(k, "style") == 0) {
            int st = atoi(v);
            if (st >= 1 && st <= 3) a->style = st;
        } else if (strcmp(k, "background") == 0) {
            if (strcmp(v, "solid") == 0) a->solid_bg = true;
            else if (strcmp(v, "wallpaper") == 0) a->solid_bg = false;
        }
    }
    fclose(f);
}

/* ---------- Wallpaper image loader (JPEG + PNG) ---------- */

struct JpgErr { struct jpeg_error_mgr pub; jmp_buf jb; };
static void jpg_err_exit(j_common_ptr cinfo) {
    struct JpgErr *e = (struct JpgErr *)cinfo->err;
    longjmp(e->jb, 1);
}

static cairo_surface_t *load_image_surface(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    unsigned char sig[8] = {0};
    size_t nr = fread(sig, 1, 8, f);
    fclose(f);
    if (nr < 4) return NULL;

    /* PNG magic */
    if (sig[0] == 0x89 && sig[1] == 'P' && sig[2] == 'N' && sig[3] == 'G') {
        cairo_surface_t *s = cairo_image_surface_create_from_png(path);
        if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS) return s;
        cairo_surface_destroy(s);
        return NULL;
    }

    /* JPEG magic */
    if (sig[0] == 0xFF && sig[1] == 0xD8) {
        f = fopen(path, "rb");
        if (!f) return NULL;
        struct jpeg_decompress_struct ci;
        struct JpgErr jerr;
        ci.err = jpeg_std_error(&jerr.pub);
        jerr.pub.error_exit = jpg_err_exit;
        cairo_surface_t *surf = NULL;
        if (setjmp(jerr.jb)) {
            jpeg_destroy_decompress(&ci);
            fclose(f);
            if (surf) cairo_surface_destroy(surf);
            return NULL;
        }
        jpeg_create_decompress(&ci);
        jpeg_stdio_src(&ci, f);
        jpeg_read_header(&ci, TRUE);
        ci.out_color_space = JCS_RGB;
        jpeg_start_decompress(&ci);

        int w = (int)ci.output_width, h = (int)ci.output_height;
        surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
        unsigned char *dst = cairo_image_surface_get_data(surf);
        int stride = cairo_image_surface_get_stride(surf);
        unsigned char *row = malloc((size_t)w * 3);
        while (ci.output_scanline < ci.output_height) {
            unsigned int y = ci.output_scanline;
            JSAMPROW rp[1] = { row };
            jpeg_read_scanlines(&ci, rp, 1);
            uint32_t *d = (uint32_t *)(dst + (size_t)y * (size_t)stride);
            for (int x = 0; x < w; x++) {
                d[x] = ((uint32_t)row[x * 3] << 16) | ((uint32_t)row[x * 3 + 1] << 8) | (uint32_t)row[x * 3 + 2];
            }
        }
        free(row);
        cairo_surface_mark_dirty(surf);
        jpeg_finish_decompress(&ci);
        jpeg_destroy_decompress(&ci);
        fclose(f);
        return surf;
    }
    return NULL;
}

static void load_current_wallpaper(LockApp *a) {
    const char *st = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
    char path[PATH_MAX] = {0};
    if (st && st[0]) snprintf(path, sizeof(path), "%s/current-wallpaper", st);
    else if (home && home[0]) snprintf(path, sizeof(path), "%s/.local/state/current-wallpaper", home);
    if (path[0]) a->wall_src = load_image_surface(path);
    if (!a->wall_src && home && home[0]) {
        snprintf(path, sizeof(path), "%s/Pictures/Wallpapers/patterns.jpg", home);
        a->wall_src = load_image_surface(path);
    }
}

/* ---------- Live battery & MPRIS status ---------- */

static void refresh_status(LockApp *a) {
    a->last_status_ms = now_ms();

    /* Battery (pure sysfs) */
    a->bat_icon[0] = '\0'; a->bat_text[0] = '\0';
    DIR *d = opendir("/sys/class/power_supply");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (strncmp(e->d_name, "BAT", 3) != 0) continue;
            char p[PATH_MAX], vb[32] = {0}, vs[32] = {0};
            snprintf(p, sizeof(p), "/sys/class/power_supply/%s/capacity", e->d_name);
            FILE *f = fopen(p, "r");
            if (f) { if (fgets(vb, sizeof(vb), f)) vb[strcspn(vb, "\r\n")] = '\0'; fclose(f); }
            snprintf(p, sizeof(p), "/sys/class/power_supply/%s/status", e->d_name);
            f = fopen(p, "r");
            if (f) { if (fgets(vs, sizeof(vs), f)) vs[strcspn(vs, "\r\n")] = '\0'; fclose(f); }
            if (vb[0]) {
                int cap = atoi(vb);
                bool chg = (strcmp(vs, "Charging") == 0);
                const char *ic = chg ? "󰂄" : (cap >= 80 ? "󰁹" : cap >= 60 ? "󰂀" : cap >= 40 ? "󰁾" : cap >= 20 ? "󰁼" : "󰁺");
                snprintf(a->bat_icon, sizeof(a->bat_icon), "%s", ic);
                snprintf(a->bat_text, sizeof(a->bat_text), "%d%%", cap);
            }
            break;
        }
        closedir(d);
    }

    /* MPRIS media (prefer Playing player) */
    MediaInfo best;
    memset(&best, 0, sizeof(best));
    FILE *fp = popen("playerctl -a metadata --format '{{playerInstance}}\t{{status}}\t{{title}}\t{{artist}}' 2>/dev/null", "r");
    if (fp) {
        char line[512];
        while (fgets(line, sizeof(line), fp)) {
            line[strcspn(line, "\r\n")] = '\0';
            char *t1 = strchr(line, '\t'); if (!t1) continue; *t1++ = '\0';
            char *t2 = strchr(t1, '\t');   if (!t2) continue; *t2++ = '\0';
            char *t3 = strchr(t2, '\t');   if (!t3) continue; *t3++ = '\0';
            if (!t2[0]) continue;
            if (!best.valid || (strcmp(t1, "Playing") == 0 && strcmp(best.status, "Playing") != 0)) {
                best.valid = true;
                snprintf(best.instance, sizeof(best.instance), "%.63s", line);
                snprintf(best.status, sizeof(best.status), "%.19s", t1);
                snprintf(best.title, sizeof(best.title), "%.127s", t2);
                snprintf(best.artist, sizeof(best.artist), "%.95s", t3);
            }
        }
        pclose(fp);
    }
    a->media = best;
}

/* ---------- PAM auth worker ---------- */

typedef struct { LockApp *app; char pass[256]; } AuthReq;

static int pam_conv_cb(int num_msg, const struct pam_message **msg,
                       struct pam_response **resp, void *appdata_ptr) {
    const char *pw = (const char *)appdata_ptr;
    struct pam_response *r = calloc((size_t)num_msg, sizeof(struct pam_response));
    if (!r) return PAM_BUF_ERR;
    for (int i = 0; i < num_msg; i++) {
        if (msg[i]->msg_style == PAM_PROMPT_ECHO_OFF || msg[i]->msg_style == PAM_PROMPT_ECHO_ON) {
            r[i].resp = strdup(pw ? pw : "");
        }
    }
    *resp = r;
    return PAM_SUCCESS;
}

static void *auth_worker(void *arg) {
    AuthReq *req = (AuthReq *)arg;
    struct pam_conv conv = { .conv = pam_conv_cb, .appdata_ptr = req->pass };
    pam_handle_t *pamh = NULL;
    const char *svc = (access("/etc/pam.d/swaylock", R_OK) == 0) ? "swaylock" : "login";
    int rc = pam_start(svc, req->app->username, &conv, &pamh);
    if (rc == PAM_SUCCESS) rc = pam_authenticate(pamh, 0);
    if (rc == PAM_SUCCESS) pam_setcred(pamh, PAM_REFRESH_CRED);
    if (pamh) pam_end(pamh, rc);
    explicit_bzero(req->pass, sizeof(req->pass));

    pthread_mutex_lock(&req->app->mu);
    req->app->verifying = false;
    req->app->auth_result = (rc == PAM_SUCCESS) ? 1 : -1;
    pthread_mutex_unlock(&req->app->mu);
    wake_main(req->app);
    free(req);
    return NULL;
}

static void submit_password(LockApp *a) {
    if (a->pass_len == 0) return;
    if (a->preview) {
        explicit_bzero(a->pass_buf, sizeof(a->pass_buf));
        a->pass_len = 0;
        snprintf(a->err_text, sizeof(a->err_text), "Preview · Tab: style · F4: bg · Esc: close");
        a->err_until_ms = now_ms() + 3000.0;
        a->needs_redraw = true;
        return;
    }
    pthread_mutex_lock(&a->mu);
    if (a->verifying) { pthread_mutex_unlock(&a->mu); return; }
    a->verifying = true;
    a->auth_result = 0;
    pthread_mutex_unlock(&a->mu);

    AuthReq *req = calloc(1, sizeof(AuthReq));
    req->app = a;
    memcpy(req->pass, a->pass_buf, a->pass_len + 1);
    explicit_bzero(a->pass_buf, sizeof(a->pass_buf));
    a->pass_len = 0;
    a->err_text[0] = '\0';
    a->needs_redraw = true;

    pthread_t tid;
    if (pthread_create(&tid, NULL, auth_worker, req) == 0) pthread_detach(tid);
    else {
        explicit_bzero(req->pass, sizeof(req->pass));
        free(req);
        pthread_mutex_lock(&a->mu);
        a->verifying = false;
        a->auth_result = -1;
        pthread_mutex_unlock(&a->mu);
    }
}

/* ---------- Drawing helpers ---------- */

static void set_col(cairo_t *cr, Color c) { cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a); }

static void rrect(cairo_t *cr, double x, double y, double w, double h, double r) {
    if (r > w * 0.5) r = w * 0.5;
    if (r > h * 0.5) r = h * 0.5;
    if (r < 0.0) r = 0.0;
    double d = M_PI / 180.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -90 * d, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, 90 * d);
    cairo_arc(cr, x + r, y + h - r, r, 90 * d, 180 * d);
    cairo_arc(cr, x + r, y + r, r, 180 * d, 270 * d);
    cairo_close_path(cr);
}

static void sel_font(LockApp *a, cairo_t *cr, double sz, bool bold) {
    cairo_font_face_t *ff = bold ? a->font_bold : a->font_reg;
    if (ff) cairo_set_font_face(cr, ff);
    else cairo_select_font_face(cr, "monospace", CAIRO_FONT_SLANT_NORMAL, bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, sz);
}

static double draw_text(LockApp *a, cairo_t *cr, const char *txt, double x, double y,
                        double sz, bool bold, Color col, int align) {
    sel_font(a, cr, sz, bold);
    cairo_text_extents_t ext, cap;
    cairo_text_extents(cr, txt, &ext);
    cairo_text_extents(cr, "H", &cap);
    double dx = x;
    if (align == 1) dx = x - ext.x_advance * 0.5;
    else if (align == 2) dx = x - ext.x_advance;
    double cap_h = (-cap.y_bearing > 1.0) ? -cap.y_bearing : sz * 0.72;
    set_col(cr, col);
    cairo_move_to(cr, floor(dx + 0.5), floor(y + cap_h * 0.5 + 0.5));
    cairo_show_text(cr, txt);
    return ext.x_advance;
}

static void draw_text_ellip(LockApp *a, cairo_t *cr, const char *txt, double x, double y,
                            double max_w, double sz, bool bold, Color col) {
    if (!txt || !txt[0] || max_w <= 6.0) return;
    sel_font(a, cr, sz, bold);
    cairo_text_extents_t ext;
    cairo_text_extents(cr, txt, &ext);
    if (ext.x_advance <= max_w) { draw_text(a, cr, txt, x, y, sz, bold, col, 0); return; }
    char buf[256];
    size_t l = strlen(txt);
    if (l > sizeof(buf) - 5) l = sizeof(buf) - 5;
    while (l > 0) {
        l--;
        while (l > 0 && (((unsigned char)txt[l] & 0xc0) == 0x80)) l--;
        memcpy(buf, txt, l);
        size_t tl = l;
        while (tl > 0 && buf[tl - 1] == ' ') tl--;
        memcpy(buf + tl, "…", 4);
        cairo_text_extents(cr, buf, &ext);
        if (ext.x_advance <= max_w || l == 0) { draw_text(a, cr, buf, x, y, sz, bold, col, 0); return; }
    }
}

static void draw_icon(LockApp *a, cairo_t *cr, const char *g, double cx, double cy, double sz, Color col) {
    sel_font(a, cr, sz, false);
    cairo_text_extents_t ext;
    cairo_text_extents(cr, g, &ext);
    set_col(cr, col);
    cairo_move_to(cr, floor(cx - (ext.x_bearing + ext.width * 0.5) + 0.5),
                  floor(cy - (ext.y_bearing + ext.height * 0.5) + 0.5));
    cairo_show_text(cr, g);
}

static void draw_icon_btn(LockApp *a, cairo_t *cr, const char *g, double x, double y,
                          bool hov, bool active) {
    const Theme *t = &a->theme;
    if (hov) {
        rrect(cr, x, y, BTN_SZ, BTN_SZ, t->inner_radius);
        set_col(cr, t->surface_hover);
        cairo_fill(cr);
    }
    draw_icon(a, cr, g, x + BTN_SZ * 0.5, y + BTN_SZ * 0.5, 13.5,
              active ? t->accent : (hov ? t->fg_bright : t->muted));
}

static void draw_dot(cairo_t *cr, double cx, double cy, double r, Color col) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, cx, cy, r, 0, 2.0 * M_PI);
    set_col(cr, col);
    cairo_fill(cr);
}

static void draw_divider(LockApp *a, cairo_t *cr, double x, double y, double w) {
    Color d = a->theme.border; d.a = 0.8;
    set_col(cr, d);
    cairo_set_line_width(cr, 1.0);
    double py = floor(y) + 0.5;
    cairo_move_to(cr, floor(x), py);
    cairo_line_to(cr, floor(x + w), py);
    cairo_stroke(cr);
}

static void draw_password_field(LockApp *a, cairo_t *cr, double x, double y, double w, double h, bool verifying) {
    const Theme *t = &a->theme;
    bool has_err = (a->err_text[0] && now_ms() < a->err_until_ms);
    bool typing = (a->pass_len > 0);

    rrect(cr, x + 0.5, y + 0.5, w - 1.0, h - 1.0, 9.0);
    set_col(cr, t->bg);
    cairo_fill_preserve(cr);
    Color bcol = has_err ? t->warn : ((typing || verifying) ? t->accent : t->border);
    set_col(cr, bcol);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    double cy = y + h * 0.5;
    draw_icon(a, cr, verifying ? "󰌾" : "❯", x + 15.0, cy, 12.0,
              (typing || verifying) ? t->accent : t->muted);

    /* Right-aligned layout + CAPS tags inside input bar */
    double rx = x + w - 10.0;
    if (a->layout_tag[0]) {
        double adv = draw_text(a, cr, a->layout_tag, rx, cy, 10.0, true, t->muted, 2);
        rx -= adv + 8.0;
    }
    if (a->caps_on) {
        double adv = draw_text(a, cr, "CAPS", rx, cy, 10.0, true, t->warn, 2);
        rx -= adv + 8.0;
    }

    double max_pw = rx - (x + 28.0);
    if (verifying) {
        draw_text(a, cr, "Verifying…", x + 28.0, cy, 12.0, false, t->fg, 0);
    } else if (typing) {
        char dots[192];
        size_t nc = 0;
        for (size_t i = 0; i < a->pass_len; i++) if (((unsigned char)a->pass_buf[i] & 0xc0) != 0x80) nc++;
        if (nc > 36) nc = 36;
        size_t pos = 0;
        for (size_t i = 0; i < nc && pos + 3 < sizeof(dots); i++) { memcpy(dots + pos, "•", 3); pos += 3; }
        dots[pos] = '\0';
        cairo_save(cr);
        cairo_rectangle(cr, x + 28.0, y + 2.0, max_pw, h - 4.0);
        cairo_clip(cr);
        double adv = draw_text(a, cr, dots, x + 28.0, cy, 13.0, false, t->fg_bright, 0);
        cairo_restore(cr);
        double caret_x = x + 28.0 + (adv > max_pw ? max_pw : adv) + 2.0;
        set_col(cr, t->accent);
        cairo_rectangle(cr, floor(caret_x), floor(cy - 7.0), 1.5, 14.0);
        cairo_fill(cr);
    } else {
        draw_text(a, cr, "Password", x + 28.0, cy, 12.0, false, t->muted, 0);
    }

    if (has_err) {
        draw_text(a, cr, a->err_text, x + 4.0, y + h + 13.0, 10.5, false, t->warn, 0);
    }
}

static void draw_media_strip(LockApp *a, cairo_t *cr, double x, double y, double w, double h, bool framed) {
    if (!a->media.valid) { a->m_btn_y = -1e6; return; }
    const Theme *t = &a->theme;
    if (framed) {
        rrect(cr, x + 0.5, y + 0.5, w - 1.0, h - 1.0, 9.0);
        set_col(cr, t->bg);
        cairo_fill_preserve(cr);
        set_col(cr, t->border);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
    }
    double cy = y + h * 0.5;
    bool playing = (strcmp(a->media.status, "Playing") == 0);
    double pad = framed ? 10.0 : 0.0;

    a->m_next_x = x + w - pad - BTN_SZ;
    a->m_play_x = a->m_next_x - BTN_SZ - 2.0;
    a->m_prev_x = a->m_play_x - BTN_SZ - 2.0;
    a->m_btn_y  = cy - BTN_SZ * 0.5;

    draw_icon_btn(a, cr, "󰒮", a->m_prev_x, a->m_btn_y, a->hov_media == 1, false);
    draw_icon_btn(a, cr, playing ? "󰏤" : "󰐊", a->m_play_x, a->m_btn_y, a->hov_media == 2, playing);
    draw_icon_btn(a, cr, "󰒭", a->m_next_x, a->m_btn_y, a->hov_media == 3, false);

    double tx = x + pad + 4.0;
    if (playing) {
        draw_dot(cr, tx + 4.0, cy, 2.7, t->accent);
        tx += 14.0;
    } else {
        tx += 2.0;
    }
    char mtxt[224];
    if (a->media.artist[0]) snprintf(mtxt, sizeof(mtxt), "%s — %s", a->media.title, a->media.artist);
    else snprintf(mtxt, sizeof(mtxt), "%s", a->media.title);
    draw_text_ellip(a, cr, mtxt, tx, cy, a->m_prev_x - tx - 8.0, 11.5, playing,
                    playing ? t->fg_bright : t->fg);
}

static void ensure_bg_cache(LockOut *o, int pw, int ph) {
    LockApp *a = o->app;
    if (o->bg_cache && o->bg_pw == pw && o->bg_ph == ph) return;
    if (o->bg_cache) { cairo_surface_destroy(o->bg_cache); o->bg_cache = NULL; }
    if (!a->wall_src) return;

    o->bg_cache = cairo_image_surface_create(CAIRO_FORMAT_RGB24, pw, ph);
    o->bg_pw = pw; o->bg_ph = ph;
    cairo_t *cr = cairo_create(o->bg_cache);
    int sw = cairo_image_surface_get_width(a->wall_src);
    int sh = cairo_image_surface_get_height(a->wall_src);
    double sx = (double)pw / (double)sw;
    double sy = (double)ph / (double)sh;
    double sc = sx > sy ? sx : sy;
    double ox = ((double)pw - sw * sc) * 0.5;
    double oy = ((double)ph - sh * sc) * 0.5;
    cairo_translate(cr, ox, oy);
    cairo_scale(cr, sc, sc);
    cairo_set_source_surface(cr, a->wall_src, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_identity_matrix(cr);
    /* Deep Void Rose obsidian scrim for high legibility without blur overhead */
    cairo_set_source_rgba(cr, 0.035, 0.035, 0.043, 0.62);
    cairo_paint(cr);
    cairo_destroy(cr);
}

/* ---------- SHM buffers & per-output render ---------- */

static void shm_rel(void *data, struct wl_buffer *b) { (void)b; ((ShmBuf *)data)->busy = false; }
static const struct wl_buffer_listener shm_ls = { .release = shm_rel };

static void shm_free(ShmBuf *b) {
    if (b->wl_buf) wl_buffer_destroy(b->wl_buf);
    if (b->data && b->data != MAP_FAILED) munmap(b->data, b->size);
    memset(b, 0, sizeof(*b));
}

static ShmBuf *shm_get(LockOut *o, int pw, int ph) {
    ShmBuf *b = !o->bufs[0].busy ? &o->bufs[0] : !o->bufs[1].busy ? &o->bufs[1] : &o->bufs[0];
    if (b->wl_buf && b->width == pw && b->height == ph) return b;
    shm_free(b);
    int stride = pw * 4;
    size_t sz = (size_t)stride * (size_t)ph;
    int fd = memfd_create("lockwl-shm", MFD_CLOEXEC);
    if (fd < 0) return NULL;
    if (ftruncate(fd, (off_t)sz) < 0) { close(fd); return NULL; }
    void *mem = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) { close(fd); return NULL; }
    struct wl_shm_pool *pool = wl_shm_create_pool(o->app->shm, fd, (int32_t)sz);
    b->wl_buf = wl_shm_pool_create_buffer(pool, 0, pw, ph, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_buffer_add_listener(b->wl_buf, &shm_ls, b);
    b->data = mem; b->size = sz; b->width = pw; b->height = ph; b->busy = false;
    return b;
}

static void render_output(LockOut *o) {
    LockApp *a = o->app;
    if (!o->configured || o->logical_w <= 0 || o->logical_h <= 0) return;

    uint32_t snum = o->scale_num > 0 ? o->scale_num : 120;
    int pw = o->viewport ? (int)((o->logical_w * (int)snum + 60) / 120) : o->logical_w;
    int ph = o->viewport ? (int)((o->logical_h * (int)snum + 60) / 120) : o->logical_h;
    ShmBuf *b = shm_get(o, pw, ph);
    if (!b) return;

    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        (unsigned char *)b->data, CAIRO_FORMAT_ARGB32, pw, ph, pw * 4);
    cairo_t *cr = cairo_create(surf);

    /* Background */
    if (!a->solid_bg && a->wall_src) {
        ensure_bg_cache(o, pw, ph);
        cairo_set_source_surface(cr, o->bg_cache, 0, 0);
        cairo_paint(cr);
    } else {
        set_col(cr, a->theme.bg);
        cairo_paint(cr);
    }

    cairo_scale(cr, (double)pw / (double)o->logical_w, (double)ph / (double)o->logical_h);

    if (o->primary) {
        double W = (double)o->logical_w, H = (double)o->logical_h;
        const Theme *t = &a->theme;

        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        a->last_minute = tm.tm_min;
        char tbuf[16], dbuf[64];
        strftime(tbuf, sizeof(tbuf), "%H:%M", &tm);
        strftime(dbuf, sizeof(dbuf), "%A, %d %b", &tm);

        bool verifying = false;
        pthread_mutex_lock(&a->mu);
        verifying = a->verifying;
        pthread_mutex_unlock(&a->mu);

        a->m_btn_y = -1e6;

        if (a->style == 1) {
            /* Style 1 — Center Minimal */
            double cx = W * 0.5;
            double ty = H * 0.30;
            draw_text(a, cr, tbuf, cx, ty, 74.0, true, t->fg_bright, 1);
            draw_text(a, cr, dbuf, cx, ty + 54.0, 14.0, false, t->fg, 1);

            double fw = 304.0, fh = 40.0;
            draw_password_field(a, cr, cx - fw * 0.5, H * 0.54, fw, fh, verifying);

            if (a->media.valid) {
                double mw = 348.0, mh = 40.0;
                draw_media_strip(a, cr, cx - mw * 0.5, H - 84.0, mw, mh, true);
            }
            if (a->bat_text[0]) {
                char bs[32];
                snprintf(bs, sizeof(bs), "%s %s", a->bat_icon, a->bat_text);
                draw_text(a, cr, bs, W - 24.0, H - 24.0, 11.5, false, t->muted, 2);
            }
        } else if (a->style == 2) {
            /* Style 2 — Swiss Left (asymmetric poster) */
            double lx = floor(W * 0.09);
            double by = floor(H * 0.38);
            draw_text(a, cr, tbuf, lx, by, 84.0, true, t->fg_bright, 0);
            draw_text(a, cr, dbuf, lx + 4.0, by + 58.0, 14.0, false, t->fg, 0);

            double fw = 324.0, fh = 40.0;
            draw_password_field(a, cr, lx, by + 98.0, fw, fh, verifying);

            if (a->media.valid) {
                draw_media_strip(a, cr, lx, by + 168.0, fw, 40.0, true);
            }
            if (a->bat_text[0]) {
                char bs[32];
                snprintf(bs, sizeof(bs), "%s %s", a->bat_icon, a->bat_text);
                draw_text(a, cr, bs, lx + 4.0, H - 28.0, 11.5, false, t->muted, 0);
            }
        } else {
            /* Style 3 — Obsidian Card (unified Void Rose cockpit) */
            double cw = 368.0;
            double ch = a->media.valid ? 250.0 : 196.0;
            double cx = floor((W - cw) * 0.5);
            double cy = floor((H - ch) * 0.5);

            rrect(cr, cx, cy, cw, ch, t->radius);
            set_col(cr, t->bg);
            cairo_fill(cr);
            rrect(cr, cx + 0.5, cy + 0.5, cw - 1.0, ch - 1.0, t->radius - 0.5);
            set_col(cr, t->border);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);

            double ix = cx + 20.0, iw = cw - 40.0;
            draw_text(a, cr, tbuf, ix, cy + 44.0, 44.0, true, t->fg_bright, 0);
            draw_text(a, cr, dbuf, ix + 2.0, cy + 78.0, 12.0, false, t->muted, 0);
            if (a->bat_text[0]) {
                char bs[32];
                snprintf(bs, sizeof(bs), "%s %s", a->bat_icon, a->bat_text);
                draw_text(a, cr, bs, ix + iw, cy + 32.0, 11.0, false, t->muted, 2);
            }

            draw_divider(a, cr, ix, cy + 102.0, iw);
            draw_password_field(a, cr, ix, cy + 120.0, iw, 38.0, verifying);

            if (a->media.valid) {
                draw_divider(a, cr, ix, cy + 190.0, iw);
                draw_media_strip(a, cr, ix, cy + 202.0, iw, 34.0, false);
            }
        }

        /* Quiet top-right preview hint ONLY when running --preview */
        if (a->preview) {
            static const char *SNAMES[4] = { "", "Center Minimal", "Swiss Left", "Obsidian Card" };
            char hbuf[128];
            snprintf(hbuf, sizeof(hbuf), "Style %d/3 · %s  |  Tab: switch · F4: %s · Esc: close",
                     a->style, SNAMES[a->style], a->solid_bg ? "wallpaper" : "solid");
            double tw = 0;
            sel_font(a, cr, 11.0, false);
            cairo_text_extents_t ext;
            cairo_text_extents(cr, hbuf, &ext);
            tw = ext.x_advance + 24.0;
            double px = W - tw - 16.0, py = 16.0;
            rrect(cr, px + 0.5, py + 0.5, tw - 1.0, 28.0, 8.0);
            set_col(cr, t->bg);
            cairo_fill_preserve(cr);
            set_col(cr, t->border);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
            draw_text(a, cr, hbuf, px + tw * 0.5, py + 14.0, 11.0, false, t->fg, 1);
        }
    }

    cairo_destroy(cr);
    cairo_surface_destroy(surf);

    if (o->viewport) wp_viewport_set_destination(o->viewport, o->logical_w, o->logical_h);
    wl_surface_attach(o->surface, b->wl_buf, 0, 0);
    wl_surface_damage_buffer(o->surface, 0, 0, pw, ph);
    b->busy = true;
    wl_surface_commit(o->surface);
}

static void render_all(LockApp *a) {
    for (int i = 0; i < a->nouts; i++) render_output(&a->outs[i]);
    a->needs_redraw = false;
}

/* ---------- Cursor & input ---------- */

static void set_cursor(LockApp *a, bool hand) {
    if (!a->pointer || !a->cursor_surface) return;
    struct wl_cursor *cur = (hand && a->cursor_pointer) ? a->cursor_pointer : a->cursor_default;
    if (!cur || cur->image_count == 0) return;
    struct wl_cursor_image *img = cur->images[0];
    struct wl_buffer *cbuf = wl_cursor_image_get_buffer(img);
    if (!cbuf) return;
    wl_pointer_set_cursor(a->pointer, a->pointer_enter_serial, a->cursor_surface,
                          (int32_t)img->hotspot_x, (int32_t)img->hotspot_y);
    wl_surface_attach(a->cursor_surface, cbuf, 0, 0);
    wl_surface_damage_buffer(a->cursor_surface, 0, 0, (int32_t)img->width, (int32_t)img->height);
    wl_surface_commit(a->cursor_surface);
    a->cursor_is_pointer = hand;
}

static void update_layout_caps(LockApp *a) {
    if (!a->xkb_state || !a->xkb_keymap) return;
    a->caps_on = xkb_state_mod_name_is_active(a->xkb_state, XKB_MOD_NAME_CAPS, XKB_STATE_MODS_EFFECTIVE) > 0;
    xkb_layout_index_t idx = xkb_state_serialize_layout(a->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    const char *lname = xkb_keymap_layout_get_name(a->xkb_keymap, idx);
    if (lname) {
        if (strstr(lname, "Portuguese") || strstr(lname, "Brazil")) snprintf(a->layout_tag, sizeof(a->layout_tag), "BR");
        else if (strstr(lname, "English") || strstr(lname, "US")) snprintf(a->layout_tag, sizeof(a->layout_tag), "US");
        else snprintf(a->layout_tag, sizeof(a->layout_tag), "%.2s", lname);
    }
}

static bool hit(double cx, double cy, double x, double y, double w, double h) {
    return cx >= x && cx <= x + w && cy >= y && cy <= y + h;
}

static void ptr_enter(void *d, struct wl_pointer *p, uint32_t ser, struct wl_surface *sf, wl_fixed_t sx, wl_fixed_t sy) {
    (void)p; LockApp *a = d;
    a->pointer_enter_serial = ser;
    a->pointer_x = wl_fixed_to_double(sx);
    a->pointer_y = wl_fixed_to_double(sy);
    a->pointer_out = NULL;
    for (int i = 0; i < a->nouts; i++) if (a->outs[i].surface == sf) { a->pointer_out = &a->outs[i]; break; }
    set_cursor(a, false);
}
static void ptr_leave(void *d, struct wl_pointer *p, uint32_t ser, struct wl_surface *sf) {
    (void)p; (void)ser; (void)sf; LockApp *a = d;
    if (a->hov_media != 0) { a->hov_media = 0; a->needs_redraw = true; }
}
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t sx, wl_fixed_t sy) {
    (void)p; (void)t; LockApp *a = d;
    a->pointer_x = wl_fixed_to_double(sx);
    a->pointer_y = wl_fixed_to_double(sy);
    int oh = a->hov_media;
    a->hov_media = 0;
    if (a->pointer_out && a->pointer_out->primary && a->media.valid && a->m_btn_y > -1e5) {
        if (hit(a->pointer_x, a->pointer_y, a->m_prev_x, a->m_btn_y, BTN_SZ, BTN_SZ)) a->hov_media = 1;
        else if (hit(a->pointer_x, a->pointer_y, a->m_play_x, a->m_btn_y, BTN_SZ, BTN_SZ)) a->hov_media = 2;
        else if (hit(a->pointer_x, a->pointer_y, a->m_next_x, a->m_btn_y, BTN_SZ, BTN_SZ)) a->hov_media = 3;
    }
    if ((a->hov_media > 0) != a->cursor_is_pointer) set_cursor(a, a->hov_media > 0);
    if (oh != a->hov_media) a->needs_redraw = true;
}
static void ptr_button(void *d, struct wl_pointer *p, uint32_t ser, uint32_t t, uint32_t btn, uint32_t st) {
    (void)p; (void)ser; (void)t; LockApp *a = d;
    if (st != WL_POINTER_BUTTON_STATE_PRESSED) return;
    if (!a->media.valid || a->hov_media <= 0) return;
    if (btn != BTN_LEFT && btn != BTN_RIGHT) return;
    if (a->hov_media == 1) {
        if (btn == BTN_RIGHT) { char *av[] = { "playerctl", "-p", a->media.instance, "position", "10-", NULL }; run_bg(av); }
        else {
            const char *sc = "if busctl --user get-property \"org.mpris.MediaPlayer2.$1\" /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player CanGoPrevious 2>/dev/null | grep -q true; then playerctl -p \"$1\" previous; else playerctl -p \"$1\" position 10-; fi";
            char *av[] = { "sh", "-c", (char *)sc, "sh", a->media.instance, NULL }; run_bg(av);
        }
    } else if (a->hov_media == 2 && btn == BTN_LEFT) {
        char *av[] = { "playerctl", "-p", a->media.instance, "play-pause", NULL }; run_bg(av);
        snprintf(a->media.status, sizeof(a->media.status), "%s", strcmp(a->media.status, "Playing") == 0 ? "Paused" : "Playing");
    } else if (a->hov_media == 3) {
        if (btn == BTN_RIGHT) { char *av[] = { "playerctl", "-p", a->media.instance, "position", "10+", NULL }; run_bg(av); }
        else {
            const char *sc = "if busctl --user get-property \"org.mpris.MediaPlayer2.$1\" /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player CanGoNext 2>/dev/null | grep -q true; then playerctl -p \"$1\" next; else playerctl -p \"$1\" position 10+; fi";
            char *av[] = { "sh", "-c", (char *)sc, "sh", a->media.instance, NULL }; run_bg(av);
        }
    }
    a->last_status_ms = now_ms() - 1650.0; /* refresh metadata shortly */
    a->needs_redraw = true;
}
static void ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t ax, wl_fixed_t v) { (void)d;(void)p;(void)t;(void)ax;(void)v; }
static void ptr_frame(void *d, struct wl_pointer *p) { (void)d;(void)p; }
static void ptr_asrc(void *d, struct wl_pointer *p, uint32_t s) { (void)d;(void)p;(void)s; }
static void ptr_astop(void *d, struct wl_pointer *p, uint32_t t, uint32_t ax) { (void)d;(void)p;(void)t;(void)ax; }
static void ptr_adisc(void *d, struct wl_pointer *p, uint32_t ax, int32_t s) { (void)d;(void)p;(void)ax;(void)s; }
static const struct wl_pointer_listener ptr_ls = {
    .enter = ptr_enter, .leave = ptr_leave, .motion = ptr_motion, .button = ptr_button,
    .axis = ptr_axis, .frame = ptr_frame, .axis_source = ptr_asrc, .axis_stop = ptr_astop, .axis_discrete = ptr_adisc
};

static void kbd_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t sz) {
    (void)k; LockApp *a = d;
    if (fmt != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
    char *m = mmap(NULL, sz, PROT_READ, MAP_PRIVATE, fd, 0);
    if (m != MAP_FAILED) {
        if (a->xkb_state) xkb_state_unref(a->xkb_state);
        if (a->xkb_keymap) xkb_keymap_unref(a->xkb_keymap);
        a->xkb_keymap = xkb_keymap_new_from_string(a->xkb_ctx, m, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
        if (a->xkb_keymap) a->xkb_state = xkb_state_new(a->xkb_keymap);
        munmap(m, sz);
        update_layout_caps(a);
        a->needs_redraw = true;
    }
    close(fd);
}
static void kbd_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *ks) { (void)d;(void)k;(void)s;(void)sf;(void)ks; }
static void kbd_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) { (void)d;(void)k;(void)s;(void)sf; }
static void kbd_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t lck, uint32_t grp) {
    (void)k; (void)s; LockApp *a = d;
    if (a->xkb_state) {
        xkb_state_update_mask(a->xkb_state, dep, lat, lck, 0, 0, grp);
        update_layout_caps(a);
        a->needs_redraw = true;
    }
}
static void kbd_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t dl) { (void)d;(void)k;(void)r;(void)dl; }

static void kbd_key(void *d, struct wl_keyboard *k, uint32_t ser, uint32_t t, uint32_t key, uint32_t st) {
    (void)k; (void)ser; (void)t; LockApp *a = d;
    if (st != WL_KEYBOARD_KEY_STATE_PRESSED || !a->xkb_state) return;

    xkb_keysym_t sym = xkb_state_key_get_one_sym(a->xkb_state, key + 8);
    bool ctrl = xkb_state_mod_name_is_active(a->xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;

    /* Hardware media / volume / brightness keys work cleanly while locked */
    if (sym == XKB_KEY_XF86AudioPlay) { char *av[] = { "playerctl", "play-pause", NULL }; run_bg(av); a->last_status_ms = now_ms() - 1650.0; return; }
    if (sym == XKB_KEY_XF86AudioNext) { char *av[] = { "playerctl", "next", NULL }; run_bg(av); a->last_status_ms = now_ms() - 1650.0; return; }
    if (sym == XKB_KEY_XF86AudioPrev) { char *av[] = { "playerctl", "previous", NULL }; run_bg(av); a->last_status_ms = now_ms() - 1650.0; return; }
    if (sym == XKB_KEY_XF86AudioMute) { char *av[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle", NULL }; run_bg(av); return; }
    if (sym == XKB_KEY_XF86AudioLowerVolume) { char *av[] = { "wpctl", "set-volume", "@DEFAULT_AUDIO_SINK@", "5%-", NULL }; run_bg(av); return; }
    if (sym == XKB_KEY_XF86AudioRaiseVolume) { char *av[] = { "wpctl", "set-volume", "-l", "1.5", "@DEFAULT_AUDIO_SINK@", "5%+", NULL }; run_bg(av); return; }
    if (sym == XKB_KEY_XF86MonBrightnessUp) { char *av[] = { "brightnessctl", "set", "+5%", NULL }; run_bg(av); return; }
    if (sym == XKB_KEY_XF86MonBrightnessDown) { char *av[] = { "brightnessctl", "set", "5%-", NULL }; run_bg(av); return; }

    /* Preview-only live style switcher */
    if (a->preview) {
        if (sym == XKB_KEY_Escape) { a->running = false; return; }
        if (sym == XKB_KEY_Tab) { a->style = (a->style % 3) + 1; a->needs_redraw = true; return; }
        if (sym == XKB_KEY_F1) { a->style = 1; a->needs_redraw = true; return; }
        if (sym == XKB_KEY_F2) { a->style = 2; a->needs_redraw = true; return; }
        if (sym == XKB_KEY_F3) { a->style = 3; a->needs_redraw = true; return; }
        if (sym == XKB_KEY_F4) { a->solid_bg = !a->solid_bg; a->needs_redraw = true; return; }
    }

    if (sym == XKB_KEY_Escape || (ctrl && (sym == XKB_KEY_u || sym == XKB_KEY_U || sym == XKB_KEY_BackSpace))) {
        explicit_bzero(a->pass_buf, sizeof(a->pass_buf));
        a->pass_len = 0;
        a->err_text[0] = '\0';
        a->needs_redraw = true;
        return;
    }
    if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        submit_password(a);
        return;
    }
    if (sym == XKB_KEY_BackSpace) {
        if (a->pass_len > 0) {
            a->pass_len--;
            while (a->pass_len > 0 && (((unsigned char)a->pass_buf[a->pass_len] & 0xc0) == 0x80)) a->pass_len--;
            a->pass_buf[a->pass_len] = '\0';
            a->needs_redraw = true;
        }
        return;
    }

    char utf8[16] = {0};
    int n = xkb_state_key_get_utf8(a->xkb_state, key + 8, utf8, sizeof(utf8));
    if (!ctrl && n > 0 && (unsigned char)utf8[0] >= 0x20) {
        if (a->pass_len + (size_t)n < sizeof(a->pass_buf)) {
            memcpy(a->pass_buf + a->pass_len, utf8, (size_t)n);
            a->pass_len += (size_t)n;
            a->pass_buf[a->pass_len] = '\0';
            a->err_text[0] = '\0';
            a->needs_redraw = true;
        }
    }
}
static const struct wl_keyboard_listener kbd_ls = {
    .keymap = kbd_keymap, .enter = kbd_enter, .leave = kbd_leave,
    .key = kbd_key, .modifiers = kbd_mods, .repeat_info = kbd_repeat
};

static void seat_caps(void *d, struct wl_seat *seat, uint32_t caps) {
    LockApp *a = d;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !a->pointer) {
        a->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(a->pointer, &ptr_ls, a);
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !a->keyboard) {
        a->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(a->keyboard, &kbd_ls, a);
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d;(void)s;(void)n; }
static const struct wl_seat_listener seat_ls = { .capabilities = seat_caps, .name = seat_name };

/* ---------- Surface & session-lock listeners ---------- */

static void frac_pref(void *d, struct wp_fractional_scale_v1 *fs, uint32_t scale) {
    (void)fs; LockOut *o = d;
    if (scale > 0 && o->scale_num != scale) { o->scale_num = scale; o->app->needs_redraw = true; }
}
static const struct wp_fractional_scale_v1_listener frac_ls = { .preferred_scale = frac_pref };

static void lock_surf_cfg(void *d, struct ext_session_lock_surface_v1 *ls, uint32_t ser, uint32_t w, uint32_t h) {
    LockOut *o = d;
    ext_session_lock_surface_v1_ack_configure(ls, ser);
    o->logical_w = (int)w; o->logical_h = (int)h;
    o->configured = true;
    render_output(o);
}
static const struct ext_session_lock_surface_v1_listener lock_surf_ls = { .configure = lock_surf_cfg };

static void layer_surf_cfg(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t ser, uint32_t w, uint32_t h) {
    LockOut *o = d;
    zwlr_layer_surface_v1_ack_configure(ls, ser);
    o->logical_w = (int)w; o->logical_h = (int)h;
    o->configured = true;
    render_output(o);
}
static void layer_surf_closed(void *d, struct zwlr_layer_surface_v1 *ls) { (void)ls; ((LockOut *)d)->app->running = false; }
static const struct zwlr_layer_surface_v1_listener layer_surf_ls = { .configure = layer_surf_cfg, .closed = layer_surf_closed };

static void attach_output_surface(LockOut *o) {
    LockApp *a = o->app;
    o->surface = wl_compositor_create_surface(a->compositor);
    if (a->viewporter) o->viewport = wp_viewporter_get_viewport(a->viewporter, o->surface);
    if (a->frac_mgr) {
        o->frac_scale = wp_fractional_scale_manager_v1_get_fractional_scale(a->frac_mgr, o->surface);
        wp_fractional_scale_v1_add_listener(o->frac_scale, &frac_ls, o);
    }
    o->scale_num = 120;
    if (a->preview) {
        o->layer_surf = zwlr_layer_shell_v1_get_layer_surface(
            a->layer_shell, o->surface, o->wl_out, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "lockwl-preview");
        zwlr_layer_surface_v1_set_anchor(o->layer_surf,
            ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
            ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_exclusive_zone(o->layer_surf, -1);
        zwlr_layer_surface_v1_set_keyboard_interactivity(o->layer_surf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
        zwlr_layer_surface_v1_add_listener(o->layer_surf, &layer_surf_ls, o);
        /* Layer-shell requires an initial empty commit to trigger configure;
         * ext-session-lock-v1 FORBIDS committing before first ack_configure + non-null buffer. */
        wl_surface_commit(o->surface);
    } else if (a->lock) {
        o->lock_surf = ext_session_lock_v1_get_lock_surface(a->lock, o->surface, o->wl_out);
        ext_session_lock_surface_v1_add_listener(o->lock_surf, &lock_surf_ls, o);
    }
}

static void lock_locked(void *d, struct ext_session_lock_v1 *l) {
    (void)l; LockApp *a = d;
    a->locked = true;
    if (a->ready_pipe_fd >= 0) {
        char ok = 1;
        ssize_t r = write(a->ready_pipe_fd, &ok, 1); (void)r;
        close(a->ready_pipe_fd);
        a->ready_pipe_fd = -1;
    }
}
static void lock_finished(void *d, struct ext_session_lock_v1 *l) {
    (void)l; LockApp *a = d;
    a->running = false;
    if (a->ready_pipe_fd >= 0) { close(a->ready_pipe_fd); a->ready_pipe_fd = -1; }
}
static const struct ext_session_lock_v1_listener lock_ls = { .locked = lock_locked, .finished = lock_finished };

static void reg_global(void *d, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
    LockApp *a = d;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        a->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        a->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        a->seat = wl_registry_bind(reg, name, &wl_seat_interface, ver < 5 ? ver : 5);
        wl_seat_add_listener(a->seat, &seat_ls, a);
    } else if (strcmp(iface, ext_session_lock_manager_v1_interface.name) == 0) {
        a->lock_mgr = wl_registry_bind(reg, name, &ext_session_lock_manager_v1_interface, 1);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        a->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1);
    } else if (strcmp(iface, wp_viewporter_interface.name) == 0) {
        a->viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    } else if (strcmp(iface, wp_fractional_scale_manager_v1_interface.name) == 0) {
        a->frac_mgr = wl_registry_bind(reg, name, &wp_fractional_scale_manager_v1_interface, 1);
    } else if (strcmp(iface, wl_output_interface.name) == 0 && a->nouts < MAX_OUTS) {
        LockOut *o = &a->outs[a->nouts];
        memset(o, 0, sizeof(*o));
        o->app = a;
        o->wl_name = name;
        o->wl_out = wl_registry_bind(reg, name, &wl_output_interface, ver < 3 ? ver : 3);
        o->primary = (a->nouts == 0);
        a->nouts++;
        if (a->lock && a->compositor) attach_output_surface(o);
    }
}
static void reg_rem(void *d, struct wl_registry *reg, uint32_t name) { (void)d;(void)reg;(void)name; }
static const struct wl_registry_listener reg_ls = { .global = reg_global, .global_remove = reg_rem };

int main(int argc, char **argv) {
    LockApp a;
    memset(&a, 0, sizeof(a));
    a.style = 1;
    a.solid_bg = false;
    a.ready_pipe_fd = -1;
    a.running = true;
    a.wake_pipe[0] = a.wake_pipe[1] = -1;
    pthread_mutex_init(&a.mu, NULL);

    load_theme(&a.theme);
    load_lock_conf(&a);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--preview") == 0) a.preview = true;
        else if (strcmp(argv[i], "-f") == 0 || strcmp(argv[i], "--daemonize") == 0) a.fork_on_lock = true;
        else if (strcmp(argv[i], "--solid") == 0) a.solid_bg = true;
        else if (strcmp(argv[i], "--wallpaper") == 0) a.solid_bg = false;
        else if (strcmp(argv[i], "--style") == 0 && i + 1 < argc) {
            int st = atoi(argv[++i]);
            if (st >= 1 && st <= 3) a.style = st;
        }
    }

    if (a.fork_on_lock && !a.preview) {
        int rp[2];
        if (pipe(rp) == 0) {
            pid_t pid = fork();
            if (pid > 0) {
                close(rp[1]);
                char c = 0;
                ssize_t r = read(rp[0], &c, 1);
                close(rp[0]);
                return (r == 1 && c == 1) ? 0 : 1;
            }
            close(rp[0]);
            setsid();
            a.ready_pipe_fd = rp[1];
        }
    }

    struct passwd *pw = getpwuid(getuid());
    snprintf(a.username, sizeof(a.username), "%s", (pw && pw->pw_name) ? pw->pw_name : (getenv("USER") ? getenv("USER") : "root"));

    if (pipe2(a.wake_pipe, O_NONBLOCK | O_CLOEXEC) != 0) return 1;

    a.display = wl_display_connect(NULL);
    if (!a.display) return 1;
    a.xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (FT_Init_FreeType(&a.ft_lib) == 0) {
        if (FT_New_Face(a.ft_lib, a.theme.font_bold, 0, &a.ft_bold) == 0)
            a.font_bold = cairo_ft_font_face_create_for_ft_face(a.ft_bold, 0);
        if (FT_New_Face(a.ft_lib, a.theme.font_regular, 0, &a.ft_reg) == 0)
            a.font_reg = cairo_ft_font_face_create_for_ft_face(a.ft_reg, 0);
    }

    load_current_wallpaper(&a);
    refresh_status(&a);

    a.registry = wl_display_get_registry(a.display);
    wl_registry_add_listener(a.registry, &reg_ls, &a);
    wl_display_roundtrip(a.display);
    wl_display_roundtrip(a.display);

    if (!a.compositor || !a.shm || a.nouts == 0) return 1;
    if (a.preview && !a.layer_shell) return 1;
    if (!a.preview && !a.lock_mgr) return 1;

    /* Cursor theme */
    const char *ct = getenv("XCURSOR_THEME");
    const char *cs = getenv("XCURSOR_SIZE");
    int csz = (cs && atoi(cs) > 0) ? atoi(cs) : 24;
    a.cursor_theme = wl_cursor_theme_load(ct && ct[0] ? ct : NULL, csz, a.shm);
    if (a.cursor_theme) {
        a.cursor_default = wl_cursor_theme_get_cursor(a.cursor_theme, "left_ptr");
        if (!a.cursor_default) a.cursor_default = wl_cursor_theme_get_cursor(a.cursor_theme, "default");
        a.cursor_pointer = wl_cursor_theme_get_cursor(a.cursor_theme, "pointer");
        if (!a.cursor_pointer) a.cursor_pointer = wl_cursor_theme_get_cursor(a.cursor_theme, "hand2");
    }
    a.cursor_surface = wl_compositor_create_surface(a.compositor);

    if (a.preview) {
        /* Preview only needs primary output */
        attach_output_surface(&a.outs[0]);
    } else {
        a.lock = ext_session_lock_manager_v1_lock(a.lock_mgr);
        ext_session_lock_v1_add_listener(a.lock, &lock_ls, &a);
        for (int i = 0; i < a.nouts; i++) attach_output_surface(&a.outs[i]);
    }
    wl_display_flush(a.display);

    int wl_fd = wl_display_get_fd(a.display);
    while (a.running) {
        while (wl_display_prepare_read(a.display) != 0) wl_display_dispatch_pending(a.display);
        wl_display_flush(a.display);

        struct pollfd pfds[2] = {
            { .fd = wl_fd, .events = POLLIN },
            { .fd = a.wake_pipe[0], .events = POLLIN },
        };
        int pr = poll(pfds, 2, 500);
        if (pr > 0 && (pfds[0].revents & POLLIN)) {
            if (wl_display_read_events(a.display) < 0) break;
        } else {
            wl_display_cancel_read(a.display);
        }
        if (pr > 0 && (pfds[1].revents & POLLIN)) {
            char drain[32];
            while (read(a.wake_pipe[0], drain, sizeof(drain)) > 0) {}
        }
        wl_display_dispatch_pending(a.display);

        /* Check PAM completion */
        int ares = 0;
        pthread_mutex_lock(&a.mu);
        ares = a.auth_result;
        a.auth_result = 0;
        pthread_mutex_unlock(&a.mu);
        if (ares == 1) {
            if (a.lock) {
                ext_session_lock_v1_unlock_and_destroy(a.lock);
                a.lock = NULL;
                wl_display_roundtrip(a.display);
            }
            a.running = false;
            break;
        } else if (ares == -1) {
            a.failed_attempts++;
            if (a.failed_attempts > 1)
                snprintf(a.err_text, sizeof(a.err_text), "Incorrect password (%d)", a.failed_attempts);
            else
                snprintf(a.err_text, sizeof(a.err_text), "Incorrect password");
            a.err_until_ms = now_ms() + 3000.0;
            a.needs_redraw = true;
        }

        /* Clear expired error message */
        if (a.err_text[0] && now_ms() >= a.err_until_ms) {
            a.err_text[0] = '\0';
            a.needs_redraw = true;
        }

        /* Update clock minute & periodic media/battery status */
        time_t tnow = time(NULL);
        struct tm tm;
        localtime_r(&tnow, &tm);
        if (tm.tm_min != a.last_minute) a.needs_redraw = true;
        if (now_ms() - a.last_status_ms >= 2000.0) {
            refresh_status(&a);
            a.needs_redraw = true;
        }

        if (a.needs_redraw) render_all(&a);
    }

    explicit_bzero(a.pass_buf, sizeof(a.pass_buf));
    for (int i = 0; i < a.nouts; i++) {
        shm_free(&a.outs[i].bufs[0]);
        shm_free(&a.outs[i].bufs[1]);
        if (a.outs[i].bg_cache) cairo_surface_destroy(a.outs[i].bg_cache);
        if (a.outs[i].lock_surf) ext_session_lock_surface_v1_destroy(a.outs[i].lock_surf);
        if (a.outs[i].layer_surf) zwlr_layer_surface_v1_destroy(a.outs[i].layer_surf);
        if (a.outs[i].viewport) wp_viewport_destroy(a.outs[i].viewport);
        if (a.outs[i].frac_scale) wp_fractional_scale_v1_destroy(a.outs[i].frac_scale);
        if (a.outs[i].surface) wl_surface_destroy(a.outs[i].surface);
        if (a.outs[i].wl_out) wl_output_destroy(a.outs[i].wl_out);
    }
    if (a.wall_src) cairo_surface_destroy(a.wall_src);
    if (a.font_bold) cairo_font_face_destroy(a.font_bold);
    if (a.font_reg) cairo_font_face_destroy(a.font_reg);
    if (a.ft_bold) FT_Done_Face(a.ft_bold);
    if (a.ft_reg) FT_Done_Face(a.ft_reg);
    if (a.ft_lib) FT_Done_FreeType(a.ft_lib);
    if (a.cursor_surface) wl_surface_destroy(a.cursor_surface);
    if (a.cursor_theme) wl_cursor_theme_destroy(a.cursor_theme);
    if (a.xkb_state) xkb_state_unref(a.xkb_state);
    if (a.xkb_keymap) xkb_keymap_unref(a.xkb_keymap);
    if (a.xkb_ctx) xkb_context_unref(a.xkb_ctx);
    if (a.wake_pipe[0] >= 0) close(a.wake_pipe[0]);
    if (a.wake_pipe[1] >= 0) close(a.wake_pipe[1]);
    if (a.display) wl_display_disconnect(a.display);
    pthread_mutex_destroy(&a.mu);
    return 0;
}
