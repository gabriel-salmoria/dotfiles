/*
 * shotpick — Pure-Wayland Smart Screenshot Selector built on wl_card.h (0 MB idle)
 *
 * Modes:
 *   shotpick          (Super+P)       — click window / drag crop / click empty or Enter = full screen -> copy
 *   shotpick --draw   (Super+Shift+P) — same smart capture -> open straight in native Void Rose shotdraw
 *   shotpick --save                   — same smart capture -> save PNG to ~/Pictures/Screenshots + copy
 *   shotpick --record (Super+Alt+P)   — toggle wf-recorder screen recording + Waybar RTMIN+9 status dot
 */

#include "wl_card.h"
#include <math.h>
#include <sys/stat.h>

#define MAX_WINS 32

typedef struct {
    double x, y, w, h;
    char appid[64];
    bool floating;
} WinRect;

typedef enum {
    ACT_COPY = 0,
    ACT_DRAW = 1,
    ACT_SAVE = 2
} CaptureAction;

typedef struct {
    CaptureAction action;

    WinRect wins[MAX_WINS];
    int nwins;
    char mon_name[64];
    double mon_x, mon_y;

    int hov_win;
    bool pointer_moved;
    bool dragging;
    double drag_x0, drag_y0;
    double drag_x1, drag_y1;

    bool do_capture;
    bool capture_full_mon;
    int cap_x, cap_y, cap_w, cap_h;
} ShotState;

static bool find_mango_sock(char *out, size_t osz) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt) return false;
    const char *sig = getenv("MANGO_INSTANCE_SIGNATURE");
    if (sig && sig[0]) {
        snprintf(out, osz, "%s/mango-%s.sock", rt, sig);
        if (access(out, F_OK) == 0) return true;
    }
    DIR *d = opendir(rt);
    if (!d) return false;
    struct dirent *e;
    bool ok = false;
    while ((e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "mango-", 6) == 0 && strstr(e->d_name, ".sock")) {
            snprintf(out, osz, "%s/%s", rt, e->d_name);
            ok = true;
            break;
        }
    }
    closedir(d);
    return ok;
}

static char *mango_ipc_alloc(const char *cmd) {
    char sock[PATH_MAX];
    if (!find_mango_sock(sock, sizeof(sock))) return NULL;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return NULL;
    struct timeval tv = { .tv_sec = 0, .tv_usec = 120000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%.107s", sock);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) { close(fd); return NULL; }
    if (write(fd, cmd, strlen(cmd)) < 0) { close(fd); return NULL; }

    size_t cap = 16384, len = 0;
    char *buf = malloc(cap);
    if (!buf) { close(fd); return NULL; }
    ssize_t n;
    while ((n = read(fd, buf + len, cap - len - 1)) > 0) {
        len += (size_t)n;
        if (len + 1024 >= cap) {
            cap *= 2;
            char *nb = realloc(buf, cap);
            if (!nb) break;
            buf = nb;
        }
    }
    buf[len] = '\0';
    close(fd);
    return buf;
}

static void query_mango_windows(ShotState *s) {
    s->nwins = 0;
    s->mon_name[0] = '\0';
    s->mon_x = 0.0; s->mon_y = 0.0;

    char *pos = mango_ipc_alloc("get cursorpos\n");
    if (pos) {
        wl_json_get_str(pos, "monitor", s->mon_name, sizeof(s->mon_name));
        free(pos);
    }
    if (s->mon_name[0]) {
        char mcmd[96];
        snprintf(mcmd, sizeof(mcmd), "get monitor %s\n", s->mon_name);
        char *mrep = mango_ipc_alloc(mcmd);
        if (mrep) {
            wl_json_get_num(mrep, "x", &s->mon_x);
            wl_json_get_num(mrep, "y", &s->mon_y);
            free(mrep);
        }
    }

    char *crep = mango_ipc_alloc("get all-clients\n");
    if (!crep) return;

    WinRect tiled[MAX_WINS], floats[MAX_WINS];
    int nt = 0, nf = 0;

    const char *p = crep;
    while ((p = strstr(p, "{\"id\":")) != NULL) {
        const char *end = strchr(p, '}');
        if (!end) break;
        size_t slen = (size_t)(end - p + 1);
        char *obj = malloc(slen + 1);
        if (!obj) break;
        memcpy(obj, p, slen);
        obj[slen] = '\0';

        bool vis = (strstr(obj, "\"is_visible\":true") != NULL);
        bool minm = (strstr(obj, "\"is_minimized\":true") != NULL);
        char cmon[64] = {0};
        wl_json_get_str(obj, "monitor", cmon, sizeof(cmon));
        bool same_mon = (!s->mon_name[0] || !cmon[0] || strcmp(cmon, s->mon_name) == 0);

        if (vis && !minm && same_mon) {
            WinRect r;
            memset(&r, 0, sizeof(r));
            wl_json_get_num(obj, "x", &r.x);
            wl_json_get_num(obj, "y", &r.y);
            wl_json_get_num(obj, "width", &r.w);
            wl_json_get_num(obj, "height", &r.h);
            wl_json_get_str(obj, "appid", r.appid, sizeof(r.appid));
            r.floating = (strstr(obj, "\"is_floating\":true") != NULL);
            r.x -= s->mon_x;
            r.y -= s->mon_y;
            if (r.w > 10.0 && r.h > 10.0) {
                if (r.floating && nf < MAX_WINS) floats[nf++] = r;
                else if (!r.floating && nt < MAX_WINS) tiled[nt++] = r;
            }
        }
        free(obj);
        p = end + 1;
    }
    /* Floating windows take hit-test priority over tiled windows */
    for (int i = 0; i < nf && s->nwins < MAX_WINS; i++) s->wins[s->nwins++] = floats[i];
    for (int i = 0; i < nt && s->nwins < MAX_WINS; i++) s->wins[s->nwins++] = tiled[i];
    free(crep);
}

static int find_win_at(const ShotState *s, double x, double y) {
    if (y <= WL_BAR_HEIGHT) return -1;
    for (int i = 0; i < s->nwins; i++) {
        const WinRect *r = &s->wins[i];
        if (x >= r->x && x <= r->x + r->w && y >= r->y && y <= r->y + r->h) return i;
    }
    return -1;
}

static void cb_draw(WlCard *card, cairo_t *cr, void *ud) {
    ShotState *s = (ShotState *)ud;
    const WlTheme *t = &card->theme;
    double sw = (double)card->logical_w;
    double sh = (double)card->logical_h;

    bool is_drag = s->dragging && (fabs(s->drag_x1 - s->drag_x0) > 6.0 || fabs(s->drag_y1 - s->drag_y0) > 6.0);

    /* When no window is hovered and not dragging: leave screen completely clean (no full-screen border!) */
    if (!is_drag && (s->hov_win < 0 || s->hov_win >= s->nwins)) return;

    double rx, ry, rw, rh;
    if (is_drag) {
        rx = fmin(s->drag_x0, s->drag_x1);
        ry = fmin(s->drag_y0, s->drag_y1);
        rw = fabs(s->drag_x1 - s->drag_x0);
        rh = fabs(s->drag_y1 - s->drag_y0);
    } else {
        const WinRect *w = &s->wins[s->hov_win];
        rx = w->x; ry = w->y; rw = w->w; rh = w->h;
    }

    /* Subtle dim outside selected window or drag crop */
    cairo_set_source_rgba(cr, 0.035, 0.035, 0.043, is_drag ? 0.40 : 0.28);
    if (ry > 0) cairo_rectangle(cr, 0, 0, sw, ry);
    if (ry + rh < sh) cairo_rectangle(cr, 0, ry + rh, sw, sh - (ry + rh));
    if (rx > 0) cairo_rectangle(cr, 0, ry, rx, rh);
    if (rx + rw < sw) cairo_rectangle(cr, rx + rw, ry, sw - (rx + rw), rh);
    cairo_fill(cr);

    /* Crisp Void Rose frame on hovered window or active crop */
    double rrad = is_drag ? 2.0 : 10.0;
    wl_rounded_rect(cr, rx + 1.0, ry + 1.0, rw - 2.0, rh - 2.0, rrad);
    wl_set_color(cr, t->accent);
    cairo_set_line_width(cr, 2.0);
    cairo_stroke(cr);

    /* Compact dimensions pill ONLY while dragging a custom crop */
    if (is_drag) {
        char badge[32];
        snprintf(badge, sizeof(badge), "%.0f × %.0f", rw, rh);
        wl_select_font(card, cr, 11.0, true);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, badge, &ext);
        double bw = ext.x_advance + 16.0;
        double bh = 22.0;
        double bx = rx + 6.0;
        double by = (ry >= bh + WL_BAR_HEIGHT + 8.0) ? (ry - bh - 6.0) : (ry + 6.0);
        if (bx + bw > sw - 8.0) bx = sw - bw - 8.0;
        if (bx < 8.0) bx = 8.0;

        wl_rounded_rect(cr, bx, by, bw, bh, 6.0);
        wl_set_color(cr, t->bg);
        cairo_fill_preserve(cr);
        wl_set_color(cr, t->border);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        wl_draw_text(card, cr, badge, bx + bw * 0.5, by + bh * 0.5, 11.0, true, t->fg_bright, WL_ALIGN_CENTER);
    }
}

static bool cb_motion(WlCard *card, double cx, double cy, void *ud) {
    ShotState *s = (ShotState *)ud;
    if (cx < -1e5 || cy < -1e5) return false;
    s->pointer_moved = true;
    if (s->dragging) {
        s->drag_x1 = cx;
        s->drag_y1 = cy;
        wl_card_redraw(card);
        return false;
    }
    int hw = find_win_at(s, cx, cy);
    if (hw != s->hov_win) {
        s->hov_win = hw;
        wl_card_redraw(card);
    }
    return false;
}

static void cb_click(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    ShotState *s = (ShotState *)ud;
    if (btn == BTN_RIGHT) { wl_card_quit(card); return; }
    if (btn != BTN_LEFT) return;

    s->dragging = true;
    s->drag_x0 = s->drag_x1 = cx;
    s->drag_y0 = s->drag_y1 = cy;
    s->hov_win = find_win_at(s, cx, cy);
    wl_card_redraw(card);
}

static void cb_release(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    ShotState *s = (ShotState *)ud;
    if (!s->dragging || btn != BTN_LEFT) return;
    s->dragging = false;
    s->drag_x1 = cx;
    s->drag_y1 = cy;

    double dx = fabs(s->drag_x1 - s->drag_x0);
    double dy = fabs(s->drag_y1 - s->drag_y0);

    if (dx > 6.0 && dy > 6.0) {
        s->capture_full_mon = false;
        s->cap_x = (int)floor(fmin(s->drag_x0, s->drag_x1) + s->mon_x);
        s->cap_y = (int)floor(fmin(s->drag_y0, s->drag_y1) + s->mon_y);
        s->cap_w = (int)ceil(dx);
        s->cap_h = (int)ceil(dy);
    } else if (s->hov_win >= 0 && s->hov_win < s->nwins) {
        const WinRect *w = &s->wins[s->hov_win];
        s->capture_full_mon = false;
        s->cap_x = (int)floor(w->x + s->mon_x);
        s->cap_y = (int)floor(w->y + s->mon_y);
        s->cap_w = (int)ceil(w->w);
        s->cap_h = (int)ceil(w->h);
    } else {
        s->capture_full_mon = true;
    }
    s->do_capture = true;
    wl_card_quit(card);
}

static void cb_key(WlCard *card, xkb_keysym_t sym, const char *utf8, bool ctrl, bool shift, void *ud) {
    (void)utf8; (void)ctrl; (void)shift;
    ShotState *s = (ShotState *)ud;
    if (sym == XKB_KEY_Escape || sym == XKB_KEY_q) {
        wl_card_quit(card);
        return;
    }
    if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter || sym == XKB_KEY_space) {
        s->capture_full_mon = true;
        s->do_capture = true;
        wl_card_quit(card);
    }
}

static void cb_before_loop(WlCard *card, void *ud) {
    (void)card;
    ShotState *s = (ShotState *)ud;
    query_mango_windows(s);
}

static void toggle_recording(void) {
    FILE *fp = popen("pgrep -x wf-recorder >/dev/null 2>&1 && echo 1 || echo 0", "r");
    bool rec = false;
    if (fp) { char b[8] = {0}; if (fgets(b, sizeof(b), fp) && b[0] == '1') rec = true; pclose(fp); }

    if (rec) {
        int rc = system("pkill -INT -x wf-recorder 2>/dev/null; sleep 0.12; pkill -x -RTMIN+9 wlbar 2>/dev/null || pkill -x -RTMIN+9 waybar 2>/dev/null || true");
        (void)rc;
        int rc2 = system("notify-send -a Recording -i camera-video -t 2200 'Recording' 'Saved to Videos' 2>/dev/null || true");
        (void)rc2;
        return;
    }
    pid_t p = fork();
    if (p == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        execlp("sh", "sh", "-c",
               "if ! command -v wf-recorder >/dev/null 2>&1; then "
               "  notify-send -a Recording -i camera-video -u critical -t 3000 'Recording' 'Install wf-recorder first'; exit 1; "
               "fi; "
               "mkdir -p \"$HOME/Videos\"; "
               "f=\"$HOME/Videos/recording_$(date +%Y-%m-%d_%H-%M-%S).mp4\"; "
               "wf-recorder -f \"$f\" & rpid=$!; sleep 0.15; pkill -x -RTMIN+9 wlbar 2>/dev/null || pkill -x -RTMIN+9 waybar 2>/dev/null || true; "
               "wait $rpid; pkill -x -RTMIN+9 wlbar 2>/dev/null || pkill -x -RTMIN+9 waybar 2>/dev/null || true",
               NULL);
        _exit(127);
    }
}

static void make_square_thumb(const char *src_png, const char *dst_png) {
    cairo_surface_t *src = cairo_image_surface_create_from_png(src_png);
    if (!src || cairo_surface_status(src) != CAIRO_STATUS_SUCCESS) {
        if (src) cairo_surface_destroy(src);
        return;
    }
    int sw = cairo_image_surface_get_width(src);
    int sh = cairo_image_surface_get_height(src);
    if (sw > 0 && sh > 0) {
        const int sz = 44;
        cairo_surface_t *dst = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, sz, sz);
        cairo_t *cr = cairo_create(dst);
        double sc = fmax((double)sz / (double)sw, (double)sz / (double)sh);
        double ox = ((double)sz - sw * sc) * 0.5;
        double oy = ((double)sz - sh * sc) * 0.5;
        cairo_translate(cr, ox, oy);
        cairo_scale(cr, sc, sc);
        cairo_set_source_surface(cr, src, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
        cairo_paint(cr);
        cairo_destroy(cr);
        cairo_surface_write_to_png(dst, dst_png);
        cairo_surface_destroy(dst);
    }
    cairo_surface_destroy(src);
}

static void execute_capture(const ShotState *s) {
    /* Wait 2 frames for compositor to unmap overlay cleanly */
    struct timespec ts = { .tv_sec = 0, .tv_nsec = 35000000L };
    nanosleep(&ts, NULL);

    char grim_args[160];
    if (s->capture_full_mon) {
        if (s->mon_name[0]) snprintf(grim_args, sizeof(grim_args), "-o '%s'", s->mon_name);
        else grim_args[0] = '\0';
    } else {
        snprintf(grim_args, sizeof(grim_args), "-g '%d,%d %dx%d'", s->cap_x, s->cap_y, s->cap_w, s->cap_h);
    }

    if (s->action == ACT_DRAW) {
        char cmd[512];
        snprintf(cmd, sizeof(cmd), "grim %s - | /home/gabs/.local/bin/shotdraw", grim_args);
        pid_t p = fork();
        if (p == 0) { setsid(); execlp("sh", "sh", "-c", cmd, NULL); _exit(127); }
        return;
    }

    const char *rt = getenv("XDG_RUNTIME_DIR");
    const char *home = getenv("HOME");
    char out_path[PATH_MAX], thumb_path[PATH_MAX];
    snprintf(thumb_path, sizeof(thumb_path), "%.3800s/shot-thumb.png", rt ? rt : "/tmp");
    if (s->action == ACT_SAVE) {
        char dir[PATH_MAX];
        snprintf(dir, sizeof(dir), "%.3800s/Pictures/Screenshots", home ? home : "/tmp");
        mkdir(dir, 0755);
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        char fn[64];
        strftime(fn, sizeof(fn), "%Y-%m-%d_%H-%M-%S.png", &tm);
        snprintf(out_path, sizeof(out_path), "%.3800s/%s", dir, fn);
    } else {
        snprintf(out_path, sizeof(out_path), "%.3800s/shot-preview.png", rt ? rt : "/tmp");
    }

    char cmd[PATH_MAX * 2 + 256];
    snprintf(cmd, sizeof(cmd), "grim %s '%.3800s' && wl-copy -t image/png < '%.3800s'",
             grim_args, out_path, out_path);
    if (system(cmd) == 0) {
        make_square_thumb(out_path, thumb_path);
        const char *body = (s->action == ACT_SAVE) ? "Saved to Screenshots" : "Copied to clipboard";
        pid_t p = fork();
        if (p == 0) {
            setsid();
            execlp("notify-send", "notify-send", "-a", "Screenshot",
                   "-h", "string:x-canonical-private-synchronous:screenshot",
                   "-i", thumb_path, "-t", "2500", "Screenshot", body, NULL);
            _exit(127);
        }
    }
}

int main(int argc, char **argv) {
    double t0 = wl_now_ms();
    ShotState s;
    memset(&s, 0, sizeof(s));
    s.hov_win = -1;

    bool bench = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--draw") == 0) s.action = ACT_DRAW;
        else if (strcmp(argv[i], "--save") == 0) s.action = ACT_SAVE;
        else if (strcmp(argv[i], "--save-full") == 0) {
            s.action = ACT_SAVE;
            s.capture_full_mon = true;
            execute_capture(&s);
            return 0;
        }
        else if (strcmp(argv[i], "--record") == 0) { toggle_recording(); return 0; }
        else if (strcmp(argv[i], "--bench") == 0) bench = true;
    }

    WlCard card;
    memset(&card, 0, sizeof(card));
    card.app_name           = "shotpick";
    card.mode_tag           = "overlay";
    card.anchor             = WL_ANCHOR_CENTER;
    card.fullscreen_overlay = true;
    card.use_crosshair      = true;
    card.bench_mode         = bench;
    card.t_start_ms         = t0;
    card.ud                 = &s;
    card.cb = (WlCardCallbacks){
        .on_before_loop = cb_before_loop,
        .on_draw        = cb_draw,
        .on_motion      = cb_motion,
        .on_click       = cb_click,
        .on_release     = cb_release,
        .on_key         = cb_key,
    };

    wl_card_run(&card);

    if (s.do_capture) execute_capture(&s);
    return 0;
}
