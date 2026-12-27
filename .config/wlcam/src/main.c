/*
 * wlcam — Pure-Wayland Resizable Square Camera Previewer (Void Rose / DESIGN.md)
 *
 * Features:
 *   - Floating resizable square xdg-shell window (420x420 default), works with ANY V4L2 camera
 *     (Integrated laptop webcam, USB webcam, AND wllink's dynamic "Phone Camera"!)
 *   - Supports both YUYV (v4l2loopback / UVC) and MJPEG (high-res UVC via libturbojpeg)
 *   - Aspect-preserving center-crop (cover) or fit toggle, horizontal mirror, PNG snapshot
 *   - Zero chrome at rest; hover reveals a single flat #09090b bottom bar (camera switcher + icons)
 *   - Hotplug-resilient: auto-recovers if Phone Camera turns on/off while open
 */
#define _GNU_SOURCE
#include <cairo-ft.h>
#include <cairo.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <linux/videodev2.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <turbojpeg.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>

#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#define INIT_W 420
#define INIT_H 420
#define MAX_DEVS 16
#define V4L_BUFS 4

typedef struct { double r, g, b, a; } Color;
typedef struct {
    Color bg, surface_hover, border, fg, fg_bright, muted, accent;
    char font_reg[PATH_MAX];
    char font_bold[PATH_MAX];
} Theme;

typedef struct {
    char path[32];
    char name[64];
    bool is_phone;
} CamDev;

typedef struct {
    void *start;
    size_t length;
} V4lBuf;

typedef struct {
    struct wl_buffer *wl_buf;
    void *data;
    size_t size;
    int pw, ph;
    bool busy;
} ShmBuf;

typedef enum {
    HOV_NONE = 0,
    HOV_DEV,
    HOV_MIRROR,
    HOV_FIT,
    HOV_SNAP,
    HOV_MENU_ROW,
} HovBtn;

typedef struct {
    Theme th;
    FT_Library ft_lib;
    FT_Face ft_reg, ft_bold;
    cairo_font_face_t *font_reg, *font_bold;

    /* Wayland */
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct xdg_wm_base *wm_base;
    struct zxdg_decoration_manager_v1 *deco_mgr;
    struct wp_viewporter *viewporter;
    struct wp_fractional_scale_manager_v1 *frac_mgr;

    struct wl_surface *surface;
    struct xdg_surface *xdg_surf;
    struct xdg_toplevel *toplevel;
    struct zxdg_toplevel_decoration_v1 *deco;
    struct wp_viewport *viewport;
    struct wp_fractional_scale_v1 *frac_scale;
    struct wl_pointer *pointer;
    struct wl_keyboard *keyboard;
    struct xkb_context *xkb_ctx;
    struct xkb_keymap *xkb_km;
    struct xkb_state *xkb_st;

    struct wl_surface *cursor_surface;
    struct wl_cursor_theme *cursor_theme;
    struct wl_cursor *cur_default;
    struct wl_cursor *cur_hand;
    uint32_t ptr_serial;

    ShmBuf bufs[3];
    int win_w, win_h;
    uint32_t scale_num;
    bool configured;
    bool running;
    bool needs_redraw;
    bool ptr_inside;
    double mx, my;
    HovBtn hov;
    int hov_menu_idx;
    bool menu_open;
    double menu_x, menu_y, menu_w, menu_h;

    /* View options */
    bool mirror;
    bool user_toggled_mirror;
    bool fit_mode; /* false=cover (fill square), true=fit (letterbox) */

    /* Camera device list & capture thread */
    pthread_mutex_t mu;
    CamDev devs[MAX_DEVS];
    int ndevs;
    int cur_dev;
    bool switch_requested;
    bool cap_running;
    pthread_t cap_tid;

    /* Latest decoded BGRX frame (shared between capture thread & renderer) */
    uint8_t *frame_bgrx;
    int frame_w, frame_h;
    uint64_t frame_seq;
    uint64_t drawn_seq;
    char active_name[64];
    bool has_signal;
} App;

static volatile sig_atomic_t g_stop = 0;
static void on_sig(int s) { (void)s; g_stop = 1; }

/* ---------- Theme ---------- */

static bool parse_hex(const char *s, Color *c) {
    if (!s) return false;
    while (*s && isspace((unsigned char)*s)) s++;
    if (*s == '#') s++;
    size_t n = 0;
    while (s[n] && isxdigit((unsigned char)s[n])) n++;
    if (n != 6) return false;
    unsigned v = (unsigned)strtoul(s, NULL, 16);
    c->r = ((v >> 16) & 0xff) / 255.0;
    c->g = ((v >> 8) & 0xff) / 255.0;
    c->b = (v & 0xff) / 255.0;
    c->a = 1.0;
    return true;
}

static void theme_load(Theme *t) {
    parse_hex("#09090b", &t->bg);
    parse_hex("#1c1c22", &t->surface_hover);
    parse_hex("#27272a", &t->border);
    parse_hex("#e4e4e7", &t->fg);
    parse_hex("#fafafa", &t->fg_bright);
    parse_hex("#71717a", &t->muted);
    parse_hex("#f472b6", &t->accent);
    snprintf(t->font_reg, sizeof(t->font_reg), "/usr/share/fonts/TTF/JetBrainsMonoNerdFont-Medium.ttf");
    snprintf(t->font_bold, sizeof(t->font_bold), "/usr/share/fonts/TTF/JetBrainsMonoNerdFont-SemiBold.ttf");

    const char *home = getenv("HOME");
    if (!home) return;
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "%.3900s/.config/wl-widgets/theme.conf", home);
    FILE *f = fopen(p, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *s = line;
        while (*s && isspace((unsigned char)*s)) s++;
        if (*s == '#' || !*s) continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = s, *v = eq + 1;
        char *ke = eq;
        while (ke > k && isspace((unsigned char)ke[-1])) *--ke = '\0';
        while (*v && isspace((unsigned char)*v)) v++;
        char *ve = v + strlen(v);
        while (ve > v && isspace((unsigned char)ve[-1])) *--ve = '\0';
        if (!strcmp(k, "bg")) parse_hex(v, &t->bg);
        else if (!strcmp(k, "surface_hover")) parse_hex(v, &t->surface_hover);
        else if (!strcmp(k, "border")) parse_hex(v, &t->border);
        else if (!strcmp(k, "fg")) parse_hex(v, &t->fg);
        else if (!strcmp(k, "fg_bright")) parse_hex(v, &t->fg_bright);
        else if (!strcmp(k, "muted")) parse_hex(v, &t->muted);
        else if (!strcmp(k, "accent")) parse_hex(v, &t->accent);
        else if (!strcmp(k, "font_regular")) snprintf(t->font_reg, sizeof(t->font_reg), "%s", v);
        else if (!strcmp(k, "font_bold")) snprintf(t->font_bold, sizeof(t->font_bold), "%s", v);
    }
    fclose(f);
}

/* ---------- V4L2 Enumeration & Capture Thread ---------- */

static int scan_cameras(CamDev out[MAX_DEVS]) {
    int cnt = 0;
    for (int i = 0; i < 32 && cnt < MAX_DEVS; i++) {
        char path[32];
        snprintf(path, sizeof(path), "/dev/video%d", i);
        int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        struct v4l2_capability cap;
        memset(&cap, 0, sizeof(cap));
        if (ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
            uint32_t dcaps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
            if ((dcaps & V4L2_CAP_VIDEO_CAPTURE) && (dcaps & V4L2_CAP_STREAMING)) {
                snprintf(out[cnt].path, sizeof(out[cnt].path), "%s", path);
                snprintf(out[cnt].name, sizeof(out[cnt].name), "%.63s", (const char *)cap.card);
                out[cnt].is_phone = (strstr(out[cnt].name, "Phone") != NULL);
                cnt++;
            }
        }
        close(fd);
    }
    /* Prefer Phone Camera first if live so testing wllink webcam is instant! */
    for (int i = 1; i < cnt; i++) {
        if (out[i].is_phone && !out[0].is_phone) {
            CamDev tmp = out[0];
            out[0] = out[i];
            out[i] = tmp;
            break;
        }
    }
    return cnt;
}

static bool try_set_fmt(int fd, uint32_t pixfmt, int want_w, int want_h,
                        int *out_w, int *out_h, uint32_t *out_fmt) {
    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = (uint32_t)want_w;
    fmt.fmt.pix.height = (uint32_t)want_h;
    fmt.fmt.pix.pixelformat = pixfmt;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    if (ioctl(fd, VIDIOC_S_FMT, &fmt) < 0) return false;
    if (fmt.fmt.pix.pixelformat != pixfmt) return false;
    *out_w = (int)fmt.fmt.pix.width;
    *out_h = (int)fmt.fmt.pix.height;
    *out_fmt = fmt.fmt.pix.pixelformat;
    return (*out_w > 0 && *out_h > 0);
}

static void *capture_thread(void *arg) {
    App *a = arg;
    tjhandle tj = tjInitDecompress();
    struct SwsContext *sws = NULL;
    int sws_w = 0, sws_h = 0;
    uint8_t *tmp_bgrx = NULL;
    size_t tmp_cap = 0;

    while (a->cap_running) {
        CamDev devs[MAX_DEVS];
        int ndevs = scan_cameras(devs);

        pthread_mutex_lock(&a->mu);
        memcpy(a->devs, devs, sizeof(devs));
        a->ndevs = ndevs;
        if (ndevs == 0) {
            a->cur_dev = 0;
            a->has_signal = false;
            snprintf(a->active_name, sizeof(a->active_name), "No camera");
            a->frame_seq++;
            pthread_mutex_unlock(&a->mu);
            usleep(400000);
            continue;
        }
        if (a->cur_dev >= ndevs || a->cur_dev < 0) a->cur_dev = 0;
        CamDev cur = a->devs[a->cur_dev];
        a->switch_requested = false;
        snprintf(a->active_name, sizeof(a->active_name), "%s", cur.name);
        if (!a->user_toggled_mirror) a->mirror = !cur.is_phone;
        a->frame_seq++;
        pthread_mutex_unlock(&a->mu);

        int fd = open(cur.path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) { usleep(300000); continue; }

        int fw = 0, fh = 0;
        uint32_t pfmt = 0;
        bool fmt_ok = false;
        if (cur.is_phone) {
            /* v4l2loopback uses exact YUYV stream written by wllink-cam */
            struct v4l2_format gf;
            memset(&gf, 0, sizeof(gf));
            gf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            if (ioctl(fd, VIDIOC_G_FMT, &gf) == 0 && gf.fmt.pix.width > 0 &&
                gf.fmt.pix.pixelformat == V4L2_PIX_FMT_YUYV) {
                fw = (int)gf.fmt.pix.width;
                fh = (int)gf.fmt.pix.height;
                pfmt = V4L2_PIX_FMT_YUYV;
                fmt_ok = true;
            }
            if (!fmt_ok) fmt_ok = try_set_fmt(fd, V4L2_PIX_FMT_YUYV, 1280, 720, &fw, &fh, &pfmt);
        } else {
            fmt_ok = try_set_fmt(fd, V4L2_PIX_FMT_MJPEG, 1280, 720, &fw, &fh, &pfmt)
                  || try_set_fmt(fd, V4L2_PIX_FMT_YUYV,  1280, 720, &fw, &fh, &pfmt)
                  || try_set_fmt(fd, V4L2_PIX_FMT_YUYV,   640, 480, &fw, &fh, &pfmt);
        }

        if (!fmt_ok) {
            close(fd);
            usleep(300000);
            continue;
        }

        struct v4l2_requestbuffers req;
        memset(&req, 0, sizeof(req));
        req.count = V4L_BUFS;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        req.memory = V4L2_MEMORY_MMAP;
        if (ioctl(fd, VIDIOC_REQBUFS, &req) < 0 || req.count == 0) {
            close(fd);
            usleep(300000);
            continue;
        }

        V4lBuf bufs[V4L_BUFS];
        memset(bufs, 0, sizeof(bufs));
        unsigned nbufs = req.count > V4L_BUFS ? V4L_BUFS : req.count;
        bool map_ok = true;
        for (unsigned i = 0; i < nbufs; i++) {
            struct v4l2_buffer b;
            memset(&b, 0, sizeof(b));
            b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            b.memory = V4L2_MEMORY_MMAP;
            b.index = i;
            if (ioctl(fd, VIDIOC_QUERYBUF, &b) < 0) { map_ok = false; break; }
            bufs[i].length = b.length;
            bufs[i].start = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, b.m.offset);
            if (bufs[i].start == MAP_FAILED) { bufs[i].start = NULL; map_ok = false; break; }
            if (ioctl(fd, VIDIOC_QBUF, &b) < 0) { map_ok = false; break; }
        }

        enum v4l2_buf_type btype = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (!map_ok || ioctl(fd, VIDIOC_STREAMON, &btype) < 0) {
            for (unsigned i = 0; i < nbufs; i++) if (bufs[i].start) munmap(bufs[i].start, bufs[i].length);
            close(fd);
            usleep(300000);
            continue;
        }

        /* Watch /dev for instant hotplug of /dev/video* (e.g. Phone Camera toggled while wlcam is open!) */
        int ino_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (ino_fd >= 0) inotify_add_watch(ino_fd, "/dev", IN_CREATE | IN_DELETE | IN_ATTRIB);

        int empty_ticks = 0;
        while (a->cap_running) {
            pthread_mutex_lock(&a->mu);
            bool sw_req = a->switch_requested;
            pthread_mutex_unlock(&a->mu);
            if (sw_req) break;

            struct pollfd pf[2] = {
                { .fd = fd, .events = POLLIN },
                { .fd = ino_fd, .events = POLLIN },
            };
            int pr = poll(pf, ino_fd >= 0 ? 2 : 1, 200);
            if (pr < 0) { if (errno == EINTR) continue; break; }
            if (ino_fd >= 0 && (pf[1].revents & POLLIN)) {
                char ibuf[2048] __attribute__((aligned(__alignof__(struct inotify_event))));
                bool vid_changed = false;
                ssize_t nr;
                while ((nr = read(ino_fd, ibuf, sizeof(ibuf))) > 0) {
                    for (char *p = ibuf; p < ibuf + nr; ) {
                        struct inotify_event *ev = (struct inotify_event *)p;
                        if (ev->len > 0 && strncmp(ev->name, "video", 5) == 0) vid_changed = true;
                        p += sizeof(*ev) + ev->len;
                    }
                }
                if (vid_changed) {
                    usleep(120000); /* let udev/v4l2loopback finish setup */
                    CamDev fresh[MAX_DEVS];
                    int fn = scan_cameras(fresh);
                    pthread_mutex_lock(&a->mu);
                    memcpy(a->devs, fresh, sizeof(fresh));
                    a->ndevs = fn;
                    int new_idx = -1;
                    for (int k = 0; k < fn; k++) {
                        if (strcmp(fresh[k].path, cur.path) == 0) { new_idx = k; break; }
                    }
                    if (new_idx >= 0) a->cur_dev = new_idx;
                    else { a->cur_dev = 0; a->switch_requested = true; }
                    pthread_mutex_unlock(&a->mu);
                }
            }
            if (pr == 0 || !(pf[0].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL))) {
                if (pr == 0 && ++empty_ticks >= 10) {
                    if (access(cur.path, R_OK) != 0) break;
                    pthread_mutex_lock(&a->mu);
                    a->has_signal = false;
                    a->frame_seq++;
                    pthread_mutex_unlock(&a->mu);
                }
                continue;
            }
            if (pf[0].revents & (POLLERR | POLLHUP | POLLNVAL)) break;
            empty_ticks = 0;

            struct v4l2_buffer b;
            memset(&b, 0, sizeof(b));
            b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            b.memory = V4L2_MEMORY_MMAP;
            if (ioctl(fd, VIDIOC_DQBUF, &b) < 0) {
                if (errno == EAGAIN) continue;
                break;
            }

            const uint8_t *src = bufs[b.index].start;
            size_t slen = b.bytesused;
            int dec_w = fw, dec_h = fh;
            bool got = false;

            if (pfmt == V4L2_PIX_FMT_MJPEG && tj && slen > 16) {
                int jw = 0, jh = 0, subs = 0, cs = 0;
                if (tjDecompressHeader3(tj, src, slen, &jw, &jh, &subs, &cs) == 0 && jw > 0 && jh > 0) {
                    size_t need = (size_t)jw * (size_t)jh * 4U;
                    if (need > tmp_cap) {
                        uint8_t *nb = realloc(tmp_bgrx, need);
                        if (nb) { tmp_bgrx = nb; tmp_cap = need; }
                    }
                    if (tmp_bgrx && tjDecompress2(tj, src, slen, tmp_bgrx, jw, jw * 4, jh,
                                                  TJPF_BGRX, TJFLAG_FASTDCT) == 0) {
                        dec_w = jw; dec_h = jh; got = true;
                    }
                }
            } else if (pfmt == V4L2_PIX_FMT_YUYV && slen >= (size_t)fw * (size_t)fh * 2U) {
                size_t need = (size_t)fw * (size_t)fh * 4U;
                if (need > tmp_cap) {
                    uint8_t *nb = realloc(tmp_bgrx, need);
                    if (nb) { tmp_bgrx = nb; tmp_cap = need; }
                }
                if (tmp_bgrx) {
                    if (!sws || sws_w != fw || sws_h != fh) {
                        sws_freeContext(sws);
                        sws = sws_getContext(fw, fh, AV_PIX_FMT_YUYV422,
                                             fw, fh, AV_PIX_FMT_BGRA, SWS_FAST_BILINEAR, NULL, NULL, NULL);
                        sws_w = fw; sws_h = fh;
                    }
                    if (sws) {
                        const uint8_t *sp[1] = { src };
                        int ss[1] = { fw * 2 };
                        uint8_t *dp[1] = { tmp_bgrx };
                        int ds[1] = { fw * 4 };
                        sws_scale(sws, sp, ss, 0, fh, dp, ds);
                        got = true;
                    }
                }
            }

            (void)ioctl(fd, VIDIOC_QBUF, &b);

            if (got && tmp_bgrx) {
                size_t bytes = (size_t)dec_w * (size_t)dec_h * 4U;
                pthread_mutex_lock(&a->mu);
                if (a->frame_w != dec_w || a->frame_h != dec_h || !a->frame_bgrx) {
                    uint8_t *nf = realloc(a->frame_bgrx, bytes);
                    if (nf) { a->frame_bgrx = nf; a->frame_w = dec_w; a->frame_h = dec_h; }
                }
                if (a->frame_bgrx) {
                    memcpy(a->frame_bgrx, tmp_bgrx, bytes);
                    a->has_signal = true;
                    a->frame_seq++;
                }
                pthread_mutex_unlock(&a->mu);
            }
        }

        if (ino_fd >= 0) close(ino_fd);
        (void)ioctl(fd, VIDIOC_STREAMOFF, &btype);
        for (unsigned i = 0; i < nbufs; i++) if (bufs[i].start) munmap(bufs[i].start, bufs[i].length);
        close(fd);
    }

    free(tmp_bgrx);
    sws_freeContext(sws);
    if (tj) tjDestroy(tj);
    return NULL;
}

/* ---------- Snapshot & Toast ---------- */

static void send_toast(const char *title, const char *body) {
    pid_t p = fork();
    if (p == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        pid_t p2 = fork();
        if (p2 == 0) {
            execlp("notify-send", "notify-send", "-a", "Camera", "-t", "3000",
                   "--", title, body, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    } else if (p > 0) {
        waitpid(p, NULL, WNOHANG);
    }
}

static void take_snapshot(App *a) {
    pthread_mutex_lock(&a->mu);
    if (!a->has_signal || !a->frame_bgrx || a->frame_w <= 0 || a->frame_h <= 0) {
        pthread_mutex_unlock(&a->mu);
        return;
    }
    int w = a->frame_w, h = a->frame_h;
    size_t sz = (size_t)w * (size_t)h * 4U;
    uint8_t *copy = malloc(sz);
    if (copy) memcpy(copy, a->frame_bgrx, sz);
    pthread_mutex_unlock(&a->mu);
    if (!copy) return;

    const char *home = getenv("HOME");
    char dir[PATH_MAX], fname[64], path[PATH_MAX];
    snprintf(dir, sizeof(dir), "%.3900s/Pictures/Camera", home ? home : "/tmp");
    mkdir(dir, 0755);
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(fname, sizeof(fname), "cam_%Y-%m-%d_%H%M%S.png", &tm);
    snprintf(path, sizeof(path), "%.3950s/%.63s", dir, fname);

    cairo_surface_t *src = cairo_image_surface_create_for_data(copy, CAIRO_FORMAT_RGB24, w, h, w * 4);
    cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
    cairo_t *cr = cairo_create(out);
    if (a->mirror) {
        cairo_translate(cr, w, 0);
        cairo_scale(cr, -1.0, 1.0);
    }
    cairo_set_source_surface(cr, src, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_write_to_png(out, path);
    cairo_surface_destroy(out);
    cairo_surface_destroy(src);
    free(copy);
    send_toast("Photo saved", fname);
}

/* ---------- Cairo Drawing ---------- */

static void set_col(cairo_t *cr, Color c) { cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a); }

static void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
    if (r > w * 0.5) r = w * 0.5;
    if (r > h * 0.5) r = h * 0.5;
    double d = M_PI / 180.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -90 * d, 0 * d);
    cairo_arc(cr, x + w - r, y + h - r, r, 0 * d, 90 * d);
    cairo_arc(cr, x + r, y + h - r, r, 90 * d, 180 * d);
    cairo_arc(cr, x + r, y + r, r, 180 * d, 270 * d);
    cairo_close_path(cr);
}

static void draw_glyph(App *a, cairo_t *cr, const char *g, double cx, double cy, double sz, Color col) {
    if (a->font_reg) cairo_set_font_face(cr, a->font_reg);
    cairo_set_font_size(cr, sz);
    cairo_text_extents_t ext;
    cairo_text_extents(cr, g, &ext);
    set_col(cr, col);
    cairo_move_to(cr, round(cx - (ext.x_bearing + ext.width * 0.5)),
                  round(cy - (ext.y_bearing + ext.height * 0.5)));
    cairo_show_text(cr, g);
}

static void draw_text_trunc(App *a, cairo_t *cr, const char *txt, double x, double cy,
                            double max_w, double sz, bool bold, Color col) {
    cairo_font_face_t *ff = bold ? a->font_bold : a->font_reg;
    if (ff) cairo_set_font_face(cr, ff);
    cairo_set_font_size(cr, sz);
    cairo_text_extents_t ext, cap;
    cairo_text_extents(cr, "H", &cap);
    double ch = (-cap.y_bearing > 1.0) ? -cap.y_bearing : sz * 0.72;

    char buf[144];
    snprintf(buf, sizeof(buf), "%.127s", txt ? txt : "");
    cairo_text_extents(cr, buf, &ext);
    if (ext.x_advance > max_w && max_w > 16.0) {
        size_t len = strlen(buf);
        while (len > 1) {
            len--;
            while (len > 0 && (((unsigned char)buf[len] & 0xc0) == 0x80)) len--;
            buf[len] = '\0';
            char tmp[144];
            snprintf(tmp, sizeof(tmp), "%.136s\xe2\x80\xa6", buf);
            cairo_text_extents(cr, tmp, &ext);
            if (ext.x_advance <= max_w) { memcpy(buf, tmp, sizeof(buf)); break; }
        }
    }
    set_col(cr, col);
    cairo_move_to(cr, round(x), round(cy + ch * 0.5));
    cairo_show_text(cr, buf);
}

static HovBtn hit_test(const App *a, double mx, double my, int *out_row) {
    if (out_row) *out_row = -1;
    if (a->menu_open && mx >= a->menu_x && mx <= a->menu_x + a->menu_w &&
        my >= a->menu_y && my <= a->menu_y + a->menu_h) {
        int idx = (int)((my - (a->menu_y + 6.0)) / 30.0);
        if (idx >= 0 && idx < a->ndevs) {
            if (out_row) *out_row = idx;
            return HOV_MENU_ROW;
        }
        return HOV_NONE;
    }
    if (!a->ptr_inside && !a->menu_open) return HOV_NONE;
    double bar_h = 34.0;
    double bx = 10.0, by = (double)a->win_h - bar_h - 10.0, bw = (double)a->win_w - 20.0;
    if (my < by || my > by + bar_h || mx < bx || mx > bx + bw) return HOV_NONE;
    double rx = bx + bw - 6.0;
    if (mx >= rx - 26.0 && mx <= rx) return HOV_SNAP;
    rx -= 28.0;
    if (mx >= rx - 26.0 && mx <= rx) return HOV_FIT;
    rx -= 28.0;
    if (mx >= rx - 26.0 && mx <= rx) return HOV_MIRROR;
    if (mx >= bx + 6.0 && mx < rx - 30.0) return HOV_DEV;
    return HOV_NONE;
}

static void draw_scene(App *a, cairo_t *cr, int lw, int lh,
                       const uint8_t *bgrx, int fw, int fh, bool has_sig,
                       const char *dev_name, int ndevs, bool show_bar) {
    const Theme *t = &a->th;
    set_col(cr, t->bg);
    cairo_paint(cr);

    if (has_sig && bgrx && fw > 0 && fh > 0) {
        cairo_surface_t *img = cairo_image_surface_create_for_data(
            (uint8_t *)bgrx, CAIRO_FORMAT_RGB24, fw, fh, fw * 4);
        double sx = (double)lw / (double)fw;
        double sy = (double)lh / (double)fh;
        double sc = a->fit_mode ? fmin(sx, sy) : fmax(sx, sy);
        double dw = (double)fw * sc;
        double dh = (double)fh * sc;
        double ox = ((double)lw - dw) * 0.5;
        double oy = ((double)lh - dh) * 0.5;

        cairo_save(cr);
        cairo_translate(cr, ox + (a->mirror ? dw : 0.0), oy);
        cairo_scale(cr, a->mirror ? -sc : sc, sc);
        cairo_set_source_surface(cr, img, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
        cairo_paint(cr);
        cairo_restore(cr);
        cairo_surface_destroy(img);
    } else {
        const char *msg = (ndevs == 0) ? "No camera detected" : "Waiting for signal\xe2\x80\xa6";
        cairo_set_font_face(cr, a->font_reg);
        cairo_set_font_size(cr, 12.5);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, msg, &ext);
        set_col(cr, t->muted);
        cairo_move_to(cr, round(((double)lw - ext.x_advance) * 0.5), round((double)lh * 0.5 + 4.0));
        cairo_show_text(cr, msg);
    }

    /* Hover-only minimal Void Rose bottom bar (100% opaque, crisp hairline) */
    if (show_bar && lw >= 200) {
        double bar_h = 34.0;
        double bx = 10.0, by = (double)lh - bar_h - 10.0, bw = (double)lw - 20.0;
        double cy = by + bar_h * 0.5;
        rounded_rect(cr, bx + 0.5, by + 0.5, bw - 1.0, bar_h - 1.0, 8.0);
        set_col(cr, t->bg);
        cairo_fill_preserve(cr);
        set_col(cr, t->border);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        /* Right action icons (Mirror, Cover/Fit, Snapshot) */
        double bsz = 24.0;
        double icon_y = cy - bsz * 0.5;
        double snap_x = bx + bw - 6.0 - bsz;
        double fit_x  = snap_x - 28.0;
        double mir_x  = fit_x - 28.0;

        if (a->hov == HOV_MIRROR) {
            rounded_rect(cr, mir_x, icon_y, bsz, bsz, 5.0);
            set_col(cr, t->surface_hover); cairo_fill(cr);
        }
        /* Crisp vector flip-horizontal glyph (left solid triangle | vertical axis | right outlined triangle) */
        {
            Color mc = a->mirror ? t->fg_bright : (a->hov == HOV_MIRROR ? t->fg : t->muted);
            double mx0 = floor(mir_x + 12.0) + 0.5;
            set_col(cr, mc);
            cairo_set_line_width(cr, 1.1);
            cairo_move_to(cr, mx0, cy - 5.5);
            cairo_line_to(cr, mx0, cy + 5.5);
            cairo_stroke(cr);
            /* Left solid triangle */
            cairo_move_to(cr, mx0 - 2.2, cy - 4.0);
            cairo_line_to(cr, mx0 - 6.2, cy + 4.0);
            cairo_line_to(cr, mx0 - 2.2, cy + 4.0);
            cairo_close_path(cr);
            cairo_fill(cr);
            /* Right outlined triangle */
            cairo_move_to(cr, mx0 + 2.2, cy - 3.5);
            cairo_line_to(cr, mx0 + 6.0, cy + 3.6);
            cairo_line_to(cr, mx0 + 2.2, cy + 3.6);
            cairo_close_path(cr);
            cairo_stroke(cr);
        }

        if (a->hov == HOV_FIT) {
            rounded_rect(cr, fit_x, icon_y, bsz, bsz, 5.0);
            set_col(cr, t->surface_hover); cairo_fill(cr);
        }
        draw_glyph(a, cr, a->fit_mode ? "\xf3\xb0\x8a\x94" : "\xf3\xb0\x8a\x93", fit_x + 12.0, cy, 13.5,
                   a->hov == HOV_FIT ? t->fg_bright : t->muted);

        if (a->hov == HOV_SNAP) {
            rounded_rect(cr, snap_x, icon_y, bsz, bsz, 5.0);
            set_col(cr, t->surface_hover); cairo_fill(cr);
        }
        draw_glyph(a, cr, "\xf3\xb0\x84\x80", snap_x + 12.0, cy, 13.5,
                   a->hov == HOV_SNAP ? t->fg_bright : t->fg);

        /* Left camera selector label */
        double lbl_max = mir_x - (bx + 18.0);
        if ((a->hov == HOV_DEV || a->menu_open) && ndevs > 0) {
            rounded_rect(cr, bx + 5.0, icon_y, lbl_max + 10.0, bsz, 5.0);
            set_col(cr, t->surface_hover); cairo_fill(cr);
        }
        char label[80];
        if (ndevs > 0) snprintf(label, sizeof(label), "%s \xe2\x96\xbe", dev_name);
        else snprintf(label, sizeof(label), "%s", dev_name);
        draw_text_trunc(a, cr, label, bx + 11.0, cy, lbl_max, 11.5, false,
                        (a->hov == HOV_DEV || a->menu_open) ? t->fg_bright : t->fg);

        /* Floating Camera Picker Overlay directly above bottom bar (03_pickers.png) */
        if (a->menu_open && ndevs > 0) {
            int rows = ndevs > 6 ? 6 : ndevs;
            double mh = 12.0 + (double)rows * 30.0;
            double mw = fmin(bw, 260.0);
            double mx0 = bx;
            double my0 = floor(by - 6.0 - mh);
            a->menu_x = mx0; a->menu_y = my0; a->menu_w = mw; a->menu_h = mh;

            rounded_rect(cr, mx0 + 0.5, my0 + 0.5, mw - 1.0, mh - 1.0, 8.0);
            set_col(cr, t->bg);
            cairo_fill_preserve(cr);
            set_col(cr, t->border);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);

            for (int i = 0; i < rows; i++) {
                double ry = my0 + 6.0 + (double)i * 30.0;
                double rcy = ry + 15.0;
                bool active = (i == a->cur_dev);
                bool hov = (a->hov == HOV_MENU_ROW && a->hov_menu_idx == i);
                if (hov) {
                    rounded_rect(cr, mx0 + 5.0, ry, mw - 10.0, 28.0, 5.0);
                    set_col(cr, t->surface_hover);
                    cairo_fill(cr);
                }
                if (active) {
                    cairo_new_sub_path(cr);
                    cairo_arc(cr, mx0 + 16.0, rcy, 3.0, 0, 2.0 * M_PI);
                    set_col(cr, t->fg_bright);
                    cairo_fill(cr);
                }
                draw_text_trunc(a, cr, a->devs[i].name, mx0 + 26.0, rcy, mw - 36.0, 11.5, active,
                                active ? t->fg_bright : (hov ? t->fg_bright : t->fg));
            }
        }
    }
}

/* ---------- Wayland Plumbing ---------- */

static void shm_release(void *d, struct wl_buffer *b) { (void)b; ((ShmBuf *)d)->busy = false; }
static const struct wl_buffer_listener shm_lis = { .release = shm_release };

static void shm_free(ShmBuf *b) {
    if (b->wl_buf) wl_buffer_destroy(b->wl_buf);
    if (b->data && b->data != MAP_FAILED) munmap(b->data, b->size);
    memset(b, 0, sizeof(*b));
}

static ShmBuf *shm_get(App *a, int pw, int ph) {
    ShmBuf *b = NULL;
    for (int i = 0; i < 3; i++) {
        if (!a->bufs[i].busy) { b = &a->bufs[i]; break; }
    }
    /* Never overwrite a buffer still held by the compositor (prevents tearing/flicker!) */
    if (!b) return NULL;
    if (b->wl_buf && b->pw == pw && b->ph == ph) return b;
    shm_free(b);
    int stride = pw * 4;
    size_t sz = (size_t)stride * (size_t)ph;
    int fd = memfd_create("wlcam-shm", MFD_CLOEXEC);
    if (fd < 0) return NULL;
    if (ftruncate(fd, (off_t)sz) < 0) { close(fd); return NULL; }
    void *mem = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) { close(fd); return NULL; }
    struct wl_shm_pool *pool = wl_shm_create_pool(a->shm, fd, (int32_t)sz);
    b->wl_buf = wl_shm_pool_create_buffer(pool, 0, pw, ph, stride, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_buffer_add_listener(b->wl_buf, &shm_lis, b);
    b->data = mem; b->size = sz; b->pw = pw; b->ph = ph; b->busy = false;
    return b;
}

static void render_frame(App *a) {
    if (!a->configured || a->win_w <= 0 || a->win_h <= 0) return;
    double scale = (a->scale_num > 0) ? ((double)a->scale_num / 120.0) : 1.0;
    int pw = (int)lround((double)a->win_w * scale);
    int ph = (int)lround((double)a->win_h * scale);
    if (pw < 1 || ph < 1) return;
    ShmBuf *b = shm_get(a, pw, ph);
    if (!b) return;

    cairo_surface_t *cs = cairo_image_surface_create_for_data(b->data, CAIRO_FORMAT_RGB24, pw, ph, pw * 4);
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, scale, scale);

    pthread_mutex_lock(&a->mu);
    draw_scene(a, cr, a->win_w, a->win_h, a->frame_bgrx, a->frame_w, a->frame_h,
               a->has_signal, a->active_name, a->ndevs, a->ptr_inside || a->menu_open || !a->has_signal);
    a->drawn_seq = a->frame_seq;
    pthread_mutex_unlock(&a->mu);

    cairo_destroy(cr);
    cairo_surface_destroy(cs);

    b->busy = true;
    if (a->viewport) wp_viewport_set_destination(a->viewport, a->win_w, a->win_h);
    wl_surface_attach(a->surface, b->wl_buf, 0, 0);
    wl_surface_damage_buffer(a->surface, 0, 0, pw, ph);
    wl_surface_commit(a->surface);
}

static void cycle_camera(App *a) {
    pthread_mutex_lock(&a->mu);
    if (a->ndevs > 1) {
        a->cur_dev = (a->cur_dev + 1) % a->ndevs;
        a->switch_requested = true;
    }
    pthread_mutex_unlock(&a->mu);
}

static void set_cursor(App *a, bool hand) {
    if (!a->pointer || !a->cursor_surface) return;
    struct wl_cursor *cur = (hand && a->cur_hand) ? a->cur_hand : a->cur_default;
    if (!cur || cur->image_count == 0) return;
    struct wl_cursor_image *img = cur->images[0];
    wl_surface_attach(a->cursor_surface, wl_cursor_image_get_buffer(img), 0, 0);
    wl_surface_damage_buffer(a->cursor_surface, 0, 0, (int32_t)img->width, (int32_t)img->height);
    wl_surface_commit(a->cursor_surface);
    wl_pointer_set_cursor(a->pointer, a->ptr_serial, a->cursor_surface,
                          (int32_t)img->hotspot_x, (int32_t)img->hotspot_y);
}

static void select_camera(App *a, int idx) {
    pthread_mutex_lock(&a->mu);
    if (idx >= 0 && idx < a->ndevs && idx != a->cur_dev) {
        a->cur_dev = idx;
        a->switch_requested = true;
    }
    pthread_mutex_unlock(&a->mu);
}

static void ptr_enter(void *d, struct wl_pointer *p, uint32_t ser, struct wl_surface *s,
                      wl_fixed_t x, wl_fixed_t y) {
    (void)p; (void)s;
    App *a = d;
    a->ptr_serial = ser; a->ptr_inside = true;
    a->mx = wl_fixed_to_double(x); a->my = wl_fixed_to_double(y);
    a->hov = hit_test(a, a->mx, a->my, &a->hov_menu_idx);
    set_cursor(a, a->hov != HOV_NONE);
    a->needs_redraw = true;
}
static void ptr_leave(void *d, struct wl_pointer *p, uint32_t ser, struct wl_surface *s) {
    (void)p; (void)ser; (void)s;
    App *a = d; a->ptr_inside = false; a->hov = HOV_NONE; a->hov_menu_idx = -1;
    a->needs_redraw = true;
}
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)p; (void)t;
    App *a = d;
    a->mx = wl_fixed_to_double(x); a->my = wl_fixed_to_double(y);
    int r = -1;
    HovBtn h = hit_test(a, a->mx, a->my, &r);
    if (h != a->hov || r != a->hov_menu_idx) {
        a->hov = h; a->hov_menu_idx = r;
        set_cursor(a, h != HOV_NONE);
        a->needs_redraw = true;
    }
}
static void ptr_button(void *d, struct wl_pointer *p, uint32_t ser, uint32_t t, uint32_t btn, uint32_t st) {
    (void)p; (void)ser; (void)t;
    if (btn != BTN_LEFT || st != WL_POINTER_BUTTON_STATE_PRESSED) return;
    App *a = d;
    int row = -1;
    HovBtn h = hit_test(a, a->mx, a->my, &row);
    if (h == HOV_MENU_ROW && row >= 0) {
        a->menu_open = false;
        a->needs_redraw = true;
        select_camera(a, row);
        return;
    }
    if (h != HOV_DEV) a->menu_open = false;
    a->needs_redraw = true;
    switch (h) {
    case HOV_DEV: {
        /* Rescan on open so newly plugged cameras always show up immediately */
        CamDev fresh[MAX_DEVS];
        int fn = scan_cameras(fresh);
        pthread_mutex_lock(&a->mu);
        if (fn > 0) {
            char cur_path[32] = {0};
            if (a->cur_dev >= 0 && a->cur_dev < a->ndevs)
                snprintf(cur_path, sizeof(cur_path), "%s", a->devs[a->cur_dev].path);
            memcpy(a->devs, fresh, sizeof(fresh));
            a->ndevs = fn;
            a->cur_dev = 0;
            for (int k = 0; k < fn; k++) {
                if (strcmp(fresh[k].path, cur_path) == 0) { a->cur_dev = k; break; }
            }
        }
        pthread_mutex_unlock(&a->mu);
        a->menu_open = !a->menu_open;
        break;
    }
    case HOV_MIRROR: a->mirror = !a->mirror; a->user_toggled_mirror = true; break;
    case HOV_FIT:    a->fit_mode = !a->fit_mode; break;
    case HOV_SNAP:   take_snapshot(a); break;
    default: break;
    }
}
static void ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) { (void)d;(void)p;(void)t;(void)a;(void)v; }
static void ptr_frame(void *d, struct wl_pointer *p) { (void)d;(void)p; }
static void ptr_axis_src(void *d, struct wl_pointer *p, uint32_t s) { (void)d;(void)p;(void)s; }
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d;(void)p;(void)t;(void)a; }
static void ptr_axis_disc(void *d, struct wl_pointer *p, uint32_t a, int32_t s) { (void)d;(void)p;(void)a;(void)s; }
static const struct wl_pointer_listener ptr_lis = {
    .enter = ptr_enter, .leave = ptr_leave, .motion = ptr_motion, .button = ptr_button,
    .axis = ptr_axis, .frame = ptr_frame, .axis_source = ptr_axis_src,
    .axis_stop = ptr_axis_stop, .axis_discrete = ptr_axis_disc,
};

static void kb_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t sz) {
    (void)k;
    App *a = d;
    if (fmt == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
        char *m = mmap(NULL, sz, PROT_READ, MAP_PRIVATE, fd, 0);
        if (m != MAP_FAILED) {
            if (a->xkb_st) xkb_state_unref(a->xkb_st);
            if (a->xkb_km) xkb_keymap_unref(a->xkb_km);
            a->xkb_km = xkb_keymap_new_from_string(a->xkb_ctx, m, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
            if (a->xkb_km) a->xkb_st = xkb_state_new(a->xkb_km);
            munmap(m, sz);
        }
    }
    close(fd);
}
static void kb_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *ks) { (void)d;(void)k;(void)s;(void)sf;(void)ks; }
static void kb_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) { (void)d;(void)k;(void)s;(void)sf; }
static void kb_key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t st) {
    (void)k;(void)s;(void)t;
    if (st != WL_KEYBOARD_KEY_STATE_PRESSED) return;
    App *a = d;
    xkb_keysym_t sym = a->xkb_st ? xkb_state_key_get_one_sym(a->xkb_st, key + 8) : XKB_KEY_NoSymbol;
    if (sym == XKB_KEY_Escape || sym == XKB_KEY_q) a->running = false;
    else if (sym == XKB_KEY_Tab) { cycle_camera(a); a->needs_redraw = true; }
    else if (sym == XKB_KEY_m) { a->mirror = !a->mirror; a->user_toggled_mirror = true; a->needs_redraw = true; }
    else if (sym == XKB_KEY_f) { a->fit_mode = !a->fit_mode; a->needs_redraw = true; }
    else if (sym == XKB_KEY_space || sym == XKB_KEY_s) take_snapshot(a);
}
static void kb_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t lck, uint32_t grp) {
    (void)k;(void)s;
    App *a = d;
    if (a->xkb_st) xkb_state_update_mask(a->xkb_st, dep, lat, lck, 0, 0, grp);
}
static void kb_rep(void *d, struct wl_keyboard *k, int32_t r, int32_t dl) { (void)d;(void)k;(void)r;(void)dl; }
static const struct wl_keyboard_listener kb_lis = {
    .keymap = kb_keymap, .enter = kb_enter, .leave = kb_leave, .key = kb_key,
    .modifiers = kb_mods, .repeat_info = kb_rep,
};

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps) {
    App *a = d;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !a->pointer) {
        a->pointer = wl_seat_get_pointer(s);
        wl_pointer_add_listener(a->pointer, &ptr_lis, a);
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !a->keyboard) {
        a->keyboard = wl_seat_get_keyboard(s);
        wl_keyboard_add_listener(a->keyboard, &kb_lis, a);
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d;(void)s;(void)n; }
static const struct wl_seat_listener seat_lis = { .capabilities = seat_caps, .name = seat_name };

static void wm_ping(void *d, struct xdg_wm_base *wm, uint32_t ser) { (void)d; xdg_wm_base_pong(wm, ser); }
static const struct xdg_wm_base_listener wm_lis = { .ping = wm_ping };

static void xdg_cfg(void *d, struct xdg_surface *s, uint32_t ser) {
    App *a = d;
    xdg_surface_ack_configure(s, ser);
    a->configured = true;
    a->needs_redraw = true;
}
static const struct xdg_surface_listener xdg_lis = { .configure = xdg_cfg };

static void top_cfg(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *st) {
    (void)t; (void)st;
    App *a = d;
    if (w >= 180 && h >= 180) { a->win_w = w; a->win_h = h; a->needs_redraw = true; }
}
static void top_close(void *d, struct xdg_toplevel *t) { (void)t; ((App *)d)->running = false; }
static const struct xdg_toplevel_listener top_lis = { .configure = top_cfg, .close = top_close };

static void frac_pref(void *d, struct wp_fractional_scale_v1 *f, uint32_t s) {
    (void)f;
    App *a = d;
    a->scale_num = s;
    a->needs_redraw = true;
}
static const struct wp_fractional_scale_v1_listener frac_lis = { .preferred_scale = frac_pref };

static void reg_global(void *d, struct wl_registry *r, uint32_t n, const char *iface, uint32_t v) {
    App *a = d;
    if (!strcmp(iface, wl_compositor_interface.name))
        a->compositor = wl_registry_bind(r, n, &wl_compositor_interface, v < 4 ? v : 4);
    else if (!strcmp(iface, wl_shm_interface.name))
        a->shm = wl_registry_bind(r, n, &wl_shm_interface, 1);
    else if (!strcmp(iface, wl_seat_interface.name) && !a->seat) {
        a->seat = wl_registry_bind(r, n, &wl_seat_interface, v < 5 ? v : 5);
        wl_seat_add_listener(a->seat, &seat_lis, a);
    } else if (!strcmp(iface, xdg_wm_base_interface.name)) {
        a->wm_base = wl_registry_bind(r, n, &xdg_wm_base_interface, v < 2 ? v : 2);
        xdg_wm_base_add_listener(a->wm_base, &wm_lis, a);
    } else if (!strcmp(iface, zxdg_decoration_manager_v1_interface.name))
        a->deco_mgr = wl_registry_bind(r, n, &zxdg_decoration_manager_v1_interface, 1);
    else if (!strcmp(iface, wp_viewporter_interface.name))
        a->viewporter = wl_registry_bind(r, n, &wp_viewporter_interface, 1);
    else if (!strcmp(iface, wp_fractional_scale_manager_v1_interface.name))
        a->frac_mgr = wl_registry_bind(r, n, &wp_fractional_scale_manager_v1_interface, 1);
}
static void reg_rem(void *d, struct wl_registry *r, uint32_t n) { (void)d;(void)r;(void)n; }
static const struct wl_registry_listener reg_lis = { .global = reg_global, .global_remove = reg_rem };

/* ---------- Offscreen Render Shot (Gate A / Gate B Audit) ---------- */

static int render_shot(const char *out_png, const char *mode) {
    App a;
    memset(&a, 0, sizeof(a));
    a.win_w = INIT_W; a.win_h = INIT_H; a.mirror = true;
    a.ndevs = 2; a.cur_dev = 0;
    snprintf(a.devs[0].name, sizeof(a.devs[0].name), "Phone Camera");
    snprintf(a.devs[1].name, sizeof(a.devs[1].name), "Integrated Camera");
    a.menu_open = (mode && strcmp(mode, "picker") == 0);
    a.hov = a.menu_open ? HOV_MENU_ROW : HOV_NONE;
    a.hov_menu_idx = 1;
    theme_load(&a.th);
    FT_Init_FreeType(&a.ft_lib);
    if (FT_New_Face(a.ft_lib, a.th.font_reg, 0, &a.ft_reg) == 0)
        a.font_reg = cairo_ft_font_face_create_for_ft_face(a.ft_reg, 0);
    if (FT_New_Face(a.ft_lib, a.th.font_bold, 0, &a.ft_bold) == 0)
        a.font_bold = cairo_ft_font_face_create_for_ft_face(a.ft_bold, 0);

    /* Synthesize a clean studio frame (16:9 -> center-cropped into 420x420 square) */
    int fw = 640, fh = 360;
    uint8_t *buf = calloc((size_t)fw * (size_t)fh, 4);
    for (int y = 0; y < fh; y++) {
        for (int x = 0; x < fw; x++) {
            double dx = (x - fw * 0.5) / 220.0, dy = (y - fh * 0.45) / 220.0;
            double d = sqrt(dx * dx + dy * dy);
            int lum = (int)(54.0 * exp(-d * d * 1.4) + 18.0);
            uint8_t *p = buf + ((size_t)y * fw + x) * 4;
            p[0] = (uint8_t)(lum + 6); p[1] = (uint8_t)lum; p[2] = (uint8_t)(lum + 4); p[3] = 255;
        }
    }

    double sc = 2.0;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, (int)(INIT_W * sc), (int)(INIT_H * sc));
    cairo_t *cr = cairo_create(s);
    cairo_scale(cr, sc, sc);
    draw_scene(&a, cr, INIT_W, INIT_H, buf, fw, fh, true, "Phone Camera", 2, true);
    /* Crisp outer border simulating MangoWM window edge */
    cairo_set_source_rgb(cr, 0.153, 0.153, 0.165);
    cairo_set_line_width(cr, 2.0);
    cairo_rectangle(cr, 1, 1, INIT_W - 2, INIT_H - 2);
    cairo_stroke(cr);
    cairo_surface_write_to_png(s, out_png);
    cairo_destroy(cr);
    cairo_surface_destroy(s);
    free(buf);
    if (a.font_reg) cairo_font_face_destroy(a.font_reg);
    if (a.font_bold) cairo_font_face_destroy(a.font_bold);
    if (a.ft_reg) FT_Done_Face(a.ft_reg);
    if (a.ft_bold) FT_Done_Face(a.ft_bold);
    if (a.ft_lib) FT_Done_FreeType(a.ft_lib);
    return 0;
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--render-shot") == 0 && i + 1 < argc) {
            return render_shot(argv[i + 1], (i + 2 < argc) ? argv[i + 2] : "hover");
        }
    }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    App a;
    memset(&a, 0, sizeof(a));
    a.win_w = INIT_W;
    a.win_h = INIT_H;
    a.scale_num = 120;
    a.running = true;
    a.mirror = true;
    snprintf(a.active_name, sizeof(a.active_name), "Camera");
    pthread_mutex_init(&a.mu, NULL);
    theme_load(&a.th);
    a.xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);

    FT_Init_FreeType(&a.ft_lib);
    if (FT_New_Face(a.ft_lib, a.th.font_reg, 0, &a.ft_reg) == 0)
        a.font_reg = cairo_ft_font_face_create_for_ft_face(a.ft_reg, 0);
    if (FT_New_Face(a.ft_lib, a.th.font_bold, 0, &a.ft_bold) == 0)
        a.font_bold = cairo_ft_font_face_create_for_ft_face(a.ft_bold, 0);

    a.display = wl_display_connect(NULL);
    if (!a.display) return 1;
    a.registry = wl_display_get_registry(a.display);
    wl_registry_add_listener(a.registry, &reg_lis, &a);
    wl_display_roundtrip(a.display);
    if (!a.compositor || !a.shm || !a.wm_base) return 1;

    a.surface = wl_compositor_create_surface(a.compositor);
    a.xdg_surf = xdg_wm_base_get_xdg_surface(a.wm_base, a.surface);
    xdg_surface_add_listener(a.xdg_surf, &xdg_lis, &a);
    a.toplevel = xdg_surface_get_toplevel(a.xdg_surf);
    xdg_toplevel_add_listener(a.toplevel, &top_lis, &a);
    xdg_toplevel_set_app_id(a.toplevel, "wlcam");
    xdg_toplevel_set_title(a.toplevel, "Camera");
    xdg_toplevel_set_min_size(a.toplevel, 180, 180);

    if (a.deco_mgr) {
        a.deco = zxdg_decoration_manager_v1_get_toplevel_decoration(a.deco_mgr, a.toplevel);
        zxdg_toplevel_decoration_v1_set_mode(a.deco, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
    if (a.viewporter) a.viewport = wp_viewporter_get_viewport(a.viewporter, a.surface);
    if (a.frac_mgr) {
        a.frac_scale = wp_fractional_scale_manager_v1_get_fractional_scale(a.frac_mgr, a.surface);
        wp_fractional_scale_v1_add_listener(a.frac_scale, &frac_lis, &a);
    }

    a.cursor_theme = wl_cursor_theme_load(getenv("XCURSOR_THEME"), 24, a.shm);
    if (!a.cursor_theme) a.cursor_theme = wl_cursor_theme_load(NULL, 24, a.shm);
    if (a.cursor_theme) {
        a.cur_default = wl_cursor_theme_get_cursor(a.cursor_theme, "left_ptr");
        a.cur_hand = wl_cursor_theme_get_cursor(a.cursor_theme, "hand2");
        if (!a.cur_hand) a.cur_hand = wl_cursor_theme_get_cursor(a.cursor_theme, "pointer");
    }
    a.cursor_surface = wl_compositor_create_surface(a.compositor);

    wl_surface_commit(a.surface);
    wl_display_roundtrip(a.display);

    a.cap_running = true;
    pthread_create(&a.cap_tid, NULL, capture_thread, &a);

    int wl_fd = wl_display_get_fd(a.display);
    a.needs_redraw = true;
    while (a.running && !g_stop) {
        pthread_mutex_lock(&a.mu);
        bool has_new_frame = (a.frame_seq != a.drawn_seq);
        pthread_mutex_unlock(&a.mu);
        if (a.needs_redraw || has_new_frame) {
            render_frame(&a);
            a.needs_redraw = false;
        }
        while (wl_display_prepare_read(a.display) != 0) wl_display_dispatch_pending(a.display);
        wl_display_flush(a.display);

        struct pollfd pf = { .fd = wl_fd, .events = POLLIN };
        int pr = poll(&pf, 1, 16); /* ~60 fps responsive video + resize */
        if (pr > 0 && (pf.revents & POLLIN)) {
            if (wl_display_read_events(a.display) < 0) break;
            wl_display_dispatch_pending(a.display);
        } else {
            wl_display_cancel_read(a.display);
        }
        while (waitpid(-1, NULL, WNOHANG) > 0) {}
    }

    a.cap_running = false;
    pthread_join(a.cap_tid, NULL);
    free(a.frame_bgrx);
    shm_free(&a.bufs[0]);
    shm_free(&a.bufs[1]);
    shm_free(&a.bufs[2]);
    if (a.cursor_surface) wl_surface_destroy(a.cursor_surface);
    if (a.cursor_theme) wl_cursor_theme_destroy(a.cursor_theme);
    if (a.frac_scale) wp_fractional_scale_v1_destroy(a.frac_scale);
    if (a.viewport) wp_viewport_destroy(a.viewport);
    if (a.deco) zxdg_toplevel_decoration_v1_destroy(a.deco);
    if (a.toplevel) xdg_toplevel_destroy(a.toplevel);
    if (a.xdg_surf) xdg_surface_destroy(a.xdg_surf);
    if (a.surface) wl_surface_destroy(a.surface);
    if (a.pointer) wl_pointer_destroy(a.pointer);
    if (a.keyboard) wl_keyboard_destroy(a.keyboard);
    if (a.seat) wl_seat_destroy(a.seat);
    if (a.deco_mgr) zxdg_decoration_manager_v1_destroy(a.deco_mgr);
    if (a.wm_base) xdg_wm_base_destroy(a.wm_base);
    if (a.frac_mgr) wp_fractional_scale_manager_v1_destroy(a.frac_mgr);
    if (a.viewporter) wp_viewporter_destroy(a.viewporter);
    if (a.shm) wl_shm_destroy(a.shm);
    if (a.compositor) wl_compositor_destroy(a.compositor);
    if (a.registry) wl_registry_destroy(a.registry);
    if (a.display) wl_display_disconnect(a.display);
    if (a.xkb_st) xkb_state_unref(a.xkb_st);
    if (a.xkb_km) xkb_keymap_unref(a.xkb_km);
    if (a.xkb_ctx) xkb_context_unref(a.xkb_ctx);
    if (a.font_reg) cairo_font_face_destroy(a.font_reg);
    if (a.font_bold) cairo_font_face_destroy(a.font_bold);
    if (a.ft_reg) FT_Done_Face(a.ft_reg);
    if (a.ft_bold) FT_Done_Face(a.ft_bold);
    if (a.ft_lib) FT_Done_FreeType(a.ft_lib);
    pthread_mutex_destroy(&a.mu);
    return 0;
}
