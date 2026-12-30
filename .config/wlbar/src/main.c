/*
 * wlbar — Single-threaded, zero-polling pure-Wayland status bar (Void Rose / DESIGN.md)
 */
#define _GNU_SOURCE
#include "audio.h"
#include "render.h"
#include "sys.h"
#include "tray.h"
#include "wl_bar.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

typedef struct {
    Renderer renderer;
    sd_bus *sess_bus;
    SysMon *sys;
    AudioMon *audio;
    TrayMon *tray;
    WlBar *bar;
    int theme_inotify_fd;
    bool running;
} App;

/* ---------- Clean Non-Blocking Child Launch with Exact WL_ANCHOR_X ---------- */

static void spawn_detached(const char *const argv[], double anchor_x, bool set_anchor) {
    pid_t p = fork();
    if (p < 0) return;
    if (p == 0) {
        setsid();
        pid_t p2 = fork();
        if (p2 != 0) _exit(0);

        /* Reset signal mask inherited from signalfd parent */
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);

        if (set_anchor) {
            char abuf[32];
            snprintf(abuf, sizeof(abuf), "%.1f", anchor_x);
            setenv("WL_ANCHOR_X", abuf, 1);
        } else {
            unsetenv("WL_ANCHOR_X");
        }

        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    waitpid(p, NULL, 0);
}

static void bin_path(char *out, size_t sz, const char *name) {
    const char *home = getenv("HOME");
    snprintf(out, sz, "%.3900s/.local/bin/%s", home ? home : "", name);
}

/* ---------- Bar Callbacks ---------- */

static void on_fill_snap(void *ud, BarSnap *snap) {
    App *app = ud;
    sys_fill_snap(app->sys, snap);
    audio_fill_snap(app->audio, snap);
    tray_fill_snap(app->tray, snap);
}

static void on_pill_click(void *ud, const BarHit *hit, int button, int output_w) {
    (void)output_w;
    App *app = ud;
    char bin[PATH_MAX];

    switch (hit->kind) {
    case PILL_CLOCK:
        bin_path(bin, sizeof(bin), "calpick");
        if (button == 2) {
            const char *av[] = { bin, "-3", NULL };
            spawn_detached(av, hit->anchor_x, false);
        } else if (button == 0) {
            const char *av[] = { bin, NULL };
            spawn_detached(av, hit->anchor_x, false);
        }
        break;

    case PILL_TRAY_ITEM: {
        MenuView mv;
        int item_idx = -1;
        if (tray_click_item(app->tray, hit->sub_idx, button,
                            (int)lround(hit->anchor_x), (int)BAR_TOTAL_H, &mv, &item_idx)) {
            wl_bar_show_menu(app->bar, item_idx, hit->anchor_x, &mv);
        }
        break;
    }

    case PILL_STATUS:
        if (button == 0 && sys_click_status(app->sys)) wl_bar_mark_dirty(app->bar);
        break;

    case PILL_PHONE:
        bin_path(bin, sizeof(bin), "wllinkpick");
        if (button == 0) {
            const char *av[] = { bin, NULL };
            spawn_detached(av, hit->anchor_x, true);
        } else if (button == 2) {
            const char *av[] = { bin, "--pair", "--center", NULL };
            spawn_detached(av, hit->anchor_x, false);
        }
        break;

    case PILL_BACKLIGHT:
        bin_path(bin, sizeof(bin), "syspick");
        if (button == 0) {
            const char *av[] = { bin, "--brightness", NULL };
            spawn_detached(av, hit->anchor_x, true);
        } else if (button == 2) {
            const char *av[] = { bin, "--displays", "--center", NULL };
            spawn_detached(av, hit->anchor_x, false);
        }
        break;

    case PILL_AUDIO:
        if (button == 1) {
            audio_toggle_mute(app->audio);
        } else {
            bin_path(bin, sizeof(bin), "audiopick");
            if (button == 2) {
                const char *av[] = { bin, "--full", NULL };
                spawn_detached(av, hit->anchor_x, false);
            } else if (button == 0) {
                const char *av[] = { bin, NULL };
                spawn_detached(av, hit->anchor_x, true);
            }
        }
        break;

    case PILL_NETWORK:
        bin_path(bin, sizeof(bin), "wifipick");
        if (button == 2) {
            const char *av[] = { bin, "--full", NULL };
            spawn_detached(av, hit->anchor_x, false);
        } else if (button == 0) {
            const char *av[] = { bin, NULL };
            spawn_detached(av, hit->anchor_x, true);
        }
        break;

    case PILL_VPN:
        if (button == 2) {
            const char *av[] = { "/usr/local/bin/wg-switch", "quick", NULL };
            spawn_detached(av, hit->anchor_x, false);
        } else if (button == 0) {
            bin_path(bin, sizeof(bin), "vpnpick");
            const char *av[] = { bin, NULL };
            spawn_detached(av, hit->anchor_x, true);
        }
        break;

    case PILL_BLUETOOTH:
        bin_path(bin, sizeof(bin), "btpick");
        if (button == 2) {
            const char *av[] = { bin, "--full", NULL };
            spawn_detached(av, hit->anchor_x, false);
        } else if (button == 0) {
            const char *av[] = { bin, NULL };
            spawn_detached(av, hit->anchor_x, true);
        }
        break;

    case PILL_BATTERY:
        if (button == 0) {
            bin_path(bin, sizeof(bin), "syspick");
            const char *av[] = { bin, "--power", NULL };
            spawn_detached(av, hit->anchor_x, true);
        } else if (button == 2) {
            const char *av[] = { "/usr/local/bin/power-epp-sync", "cycle", NULL };
            spawn_detached(av, hit->anchor_x, false);
        } else if (button == 1) {
            const char *av[] = { "/usr/local/bin/power-epp-sync", "auto", NULL };
            spawn_detached(av, hit->anchor_x, false);
        }
        break;

    case PILL_POWER:
        if (button == 0) {
            bin_path(bin, sizeof(bin), "syspick");
            const char *av[] = { bin, NULL };
            spawn_detached(av, hit->anchor_x, true);
        }
        break;

    default:
        break;
    }
}

static void on_pill_scroll(void *ud, const BarHit *hit, int dir) {
    App *app = ud;
    if (hit->kind == PILL_AUDIO) {
        audio_adjust_volume(app->audio, dir < 0 ? 0.05 : -0.05);
    } else if (hit->kind == PILL_BACKLIGHT) {
        const char *av[] = { "brightnessctl", "set", dir < 0 ? "+5%" : "5%-", NULL };
        spawn_detached(av, 0.0, false);
    }
}

static void on_menu_activate(void *ud, int tray_idx, int row_idx) {
    App *app = ud;
    MenuView *mv = wl_bar_menu_view(app->bar);
    if (!mv) return;
    int res = tray_activate_menu_row(app->tray, tray_idx, row_idx, mv);
    if (res == 0) wl_bar_update_menu(app->bar, mv);
    else wl_bar_hide_menu(app->bar);
}

/* ---------- Offscreen Deterministic Pixel-Audit Renderer (--render-shot) ---------- */

static int run_render_shot(const char *out_png, const char *mode, int w, int h) {
    Renderer r;
    render_init(&r);

    double scale = 1.25;
    int pw = (int)lround((double)w * scale);
    int ph = (int)lround((double)h * scale);

    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, scale, scale);

    /* Dark backdrop behind the transparent bar surface so pill edges & radii are crisp to inspect */
    cairo_set_source_rgba(cr, 0.07, 0.07, 0.085, 1.0);
    cairo_paint(cr);

    BarSnap snap;
    memset(&snap, 0, sizeof(snap));
    snap.ws_count = 4;
    const char *wsn[4] = { "1", "2", "3", "10" };
    for (int i = 0; i < 4; i++) {
        snap.ws[i].sort_key = atoi(wsn[i]);
        snprintf(snap.ws[i].name, sizeof(snap.ws[i].name), "%s", wsn[i]);
        snap.ws[i].active = (i == 2);
    }
    snprintf(snap.clock_str, sizeof(snap.clock_str), "Sat 26 Dec  23:05");
    snap.has_backlight = true;
    snap.backlight_pct = 65;
    snap.audio_ready = true;
    snap.audio_pct = 70;
    snap.net_kind = NET_WIFI;
    snprintf(snap.net_label, sizeof(snap.net_label), "Clairton");
    snap.vpn_connected = true;
    snprintf(snap.vpn_cc, sizeof(snap.vpn_cc), "BR");
    snap.bt_kind = BT_ON;
    snap.bt_battery = -1;
    snap.has_battery = true;
    snap.bat_pct = 24;
    snap.bat_status = BAT_DISCHARGING;
    snap.power_profile = PROF_BALANCED;

    PillKind hov_k = PILL_NONE;
    int hov_s = -1;

    cairo_surface_t *fake_tray_a = NULL, *fake_tray_b = NULL;
    if (strcmp(mode, "active") == 0 || strcmp(mode, "menu") == 0) {
        snap.recording = true;
        snap.dnd = true;
        snap.power_profile = PROF_PERF;
        snap.bt_kind = BT_CONNECTED;
        snprintf(snap.bt_alias, sizeof(snap.bt_alias), "HECATE GX05");
        snap.bt_battery = 85;
        snap.ws[0].urgent = true;

        /* Synthetic crisp 24x24 Steam/OBS style tray badges for visual layout audit */
        fake_tray_a = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 24, 24);
        cairo_t *tc = cairo_create(fake_tray_a);
        cairo_set_source_rgba(tc, 0.89, 0.89, 0.91, 1.0);
        cairo_arc(tc, 12, 12, 9, 0, 2 * M_PI);
        cairo_set_line_width(tc, 2.2);
        cairo_stroke(tc);
        cairo_arc(tc, 12, 12, 3.5, 0, 2 * M_PI);
        cairo_fill(tc);
        cairo_destroy(tc);

        fake_tray_b = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 24, 24);
        tc = cairo_create(fake_tray_b);
        cairo_set_source_rgba(tc, 0.957, 0.447, 0.714, 1.0);
        cairo_arc(tc, 12, 12, 8, 0, 2 * M_PI);
        cairo_fill(tc);
        cairo_destroy(tc);

        snap.tray_count = 2;
        snap.tray[0] = (TrayIconSnap){ .tray_idx = 0, .surface = fake_tray_a, .icon_w = 24, .icon_h = 24 };
        snap.tray[1] = (TrayIconSnap){ .tray_idx = 1, .surface = fake_tray_b, .icon_w = 24, .icon_h = 24 };
    } else if (strcmp(mode, "hover") == 0) {
        hov_k = PILL_AUDIO;
    }

    BarLayout lay;
    /* Render bar onto a temporary transparent surface, then composite over backdrop */
    cairo_surface_t *bar_s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, (int)lround(BAR_TOTAL_H * scale));
    cairo_t *bcr = cairo_create(bar_s);
    cairo_scale(bcr, scale, scale);
    render_bar(&r, bcr, w, (int)BAR_TOTAL_H, &snap, hov_k, hov_s, &lay);
    cairo_destroy(bcr);

    cairo_save(cr);
    cairo_scale(cr, 1.0 / scale, 1.0 / scale);
    cairo_set_source_surface(cr, bar_s, 0.0, 0.0);
    cairo_paint(cr);
    cairo_restore(cr);
    cairo_surface_destroy(bar_s);

    if (strcmp(mode, "menu") == 0) {
        MenuView mv;
        memset(&mv, 0, sizeof(mv));
        mv.hover_idx = 2;
        mv.rows[mv.count++] = (MenuRow){ .id = 1, .label = "Start Recording", .enabled = true, .toggle_type = 1, .toggle_state = 1 };
        mv.rows[mv.count++] = (MenuRow){ .id = 2, .label = "Start Virtual Camera", .enabled = true };
        mv.rows[mv.count++] = (MenuRow){ .id = 3, .label = "Scene Collection", .enabled = true, .has_submenu = true };
        mv.rows[mv.count++] = (MenuRow){ .id = 4, .is_separator = true };
        mv.rows[mv.count++] = (MenuRow){ .id = 5, .label = "Always On Top", .enabled = true, .toggle_type = 1, .toggle_state = 0 };
        mv.rows[mv.count++] = (MenuRow){ .id = 6, .label = "Studio Mode", .enabled = false };
        mv.rows[mv.count++] = (MenuRow){ .id = 7, .is_separator = true };
        mv.rows[mv.count++] = (MenuRow){ .id = 8, .label = "Quit OBS", .enabled = true };
        render_menu_measure(&r, &mv);

        double ax = lay.tray_x + lay.tray_w * 0.5;
        double px = floor(ax - mv.w * 0.5);
        if (px + mv.w > (double)w - 6.0) px = (double)w - mv.w - 6.0;
        if (px < 6.0) px = 6.0;
        cairo_translate(cr, px, BAR_TOTAL_H + 6.0);
        render_menu_draw(&r, cr, &mv);
    }

    cairo_status_t st = cairo_surface_write_to_png(surf, out_png);
    cairo_destroy(cr);
    cairo_surface_destroy(surf);
    if (fake_tray_a) cairo_surface_destroy(fake_tray_a);
    if (fake_tray_b) cairo_surface_destroy(fake_tray_b);
    render_destroy(&r);
    return (st == CAIRO_STATUS_SUCCESS) ? 0 : 1;
}

/* ---------- Main Single-Threaded Event Loop ---------- */

int main(int argc, char **argv) {
    if (argc >= 3 && strcmp(argv[1], "--render-shot") == 0) {
        const char *out = argv[2];
        const char *mode = (argc >= 4) ? argv[3] : "rest";
        int w = (argc >= 5) ? atoi(argv[4]) : 1536;
        int h = (argc >= 6) ? atoi(argv[5]) : (strcmp(mode, "menu") == 0 ? 300 : 48);
        return run_render_shot(out, mode, w, h);
    }

    signal(SIGPIPE, SIG_IGN);

    /* Route SIGINT/SIGTERM/SIGHUP/SIGRTMIN+{8,9,10} cleanly into signalfd */
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGHUP);
    sigaddset(&mask, SIGRTMIN + 8);
    sigaddset(&mask, SIGRTMIN + 9);
    sigaddset(&mask, SIGRTMIN + 10);
    sigaddset(&mask, SIGRTMIN + 11);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    int sig_fd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);

    App app;
    memset(&app, 0, sizeof(app));
    app.theme_inotify_fd = -1;
    app.running = true;

    render_init(&app.renderer);

    /* Watch ~/.config/wl-widgets for live theme.conf edits */
    app.theme_inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (app.theme_inotify_fd >= 0) {
        const char *home = getenv("HOME");
        if (home) {
            char dir[PATH_MAX];
            snprintf(dir, sizeof(dir), "%.3900s/.config/wl-widgets", home);
            inotify_add_watch(app.theme_inotify_fd, dir, IN_CLOSE_WRITE | IN_MOVED_TO);
        }
    }

    /* Single shared session sd-bus for StatusNotifierWatcher + DBusMenu + Mako DND */
    sd_bus_open_user(&app.sess_bus);

    app.sys = sys_create(app.sess_bus);
    app.audio = audio_create();
    app.tray = tray_create(app.sess_bus);

    WlBarCallbacks cbs = {
        .on_fill_snap = on_fill_snap,
        .on_pill_click = on_pill_click,
        .on_pill_scroll = on_pill_scroll,
        .on_menu_activate = on_menu_activate,
    };
    app.bar = wl_bar_create(&app.renderer, &cbs, &app);
    if (!app.bar) {
        fprintf(stderr, "wlbar: failed to initialize Wayland layer-shell bar\n");
        tray_destroy(app.tray);
        audio_destroy(app.audio);
        sys_destroy(app.sys);
        if (app.sess_bus) sd_bus_unref(app.sess_bus);
        if (app.theme_inotify_fd >= 0) close(app.theme_inotify_fd);
        if (sig_fd >= 0) close(sig_fd);
        render_destroy(&app.renderer);
        return 1;
    }

    enum {
        FD_WL = 0,
        FD_SESS_BUS,
        FD_SYS_BUS,
        FD_UDEV,
        FD_NETLINK,
        FD_AUDIO,
        FD_CLOCK,
        FD_SIG,
        FD_THEME,
        FD_COUNT
    };

    wl_bar_mark_dirty(app.bar);

    /* Drain any initial queued replies on session bus before entering poll() */
    if (app.sess_bus) {
        while (sd_bus_process(app.sess_bus, NULL) > 0) {}
        (void)tray_consume_dirty(app.tray);
        (void)sys_consume_dirty(app.sys);
    }

    while (app.running) {
        /* Drain any session-bus messages pulled into rqueue by synchronous calls */
        if (app.sess_bus && sd_bus_process(app.sess_bus, NULL) > 0) {
            while (sd_bus_process(app.sess_bus, NULL) > 0) {}
            if (tray_consume_dirty(app.tray) || sys_consume_dirty(app.sys)) {
                wl_bar_mark_dirty(app.bar);
            }
        }

        wl_bar_render_if_needed(app.bar);
        wl_bar_flush(app.bar);

        struct pollfd fds[FD_COUNT] = {
            [FD_WL]       = { .fd = wl_bar_get_fd(app.bar),                          .events = POLLIN },
            [FD_SESS_BUS] = { .fd = app.sess_bus ? sd_bus_get_fd(app.sess_bus) : -1, .events = POLLIN },
            [FD_SYS_BUS]  = { .fd = sys_get_sysbus_fd(app.sys),                      .events = POLLIN },
            [FD_UDEV]     = { .fd = sys_get_udev_fd(app.sys),                        .events = POLLIN },
            [FD_NETLINK]  = { .fd = sys_get_netlink_fd(app.sys),                     .events = POLLIN },
            [FD_AUDIO]    = { .fd = audio_get_fd(app.audio),                         .events = POLLIN },
            [FD_CLOCK]    = { .fd = sys_get_clock_fd(app.sys),                       .events = POLLIN },
            [FD_SIG]      = { .fd = sig_fd,                                          .events = POLLIN },
            [FD_THEME]    = { .fd = app.theme_inotify_fd,                            .events = POLLIN },
        };

        int pr = poll(fds, FD_COUNT, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }

        bool dirty = false;

        if (fds[FD_WL].revents & (POLLIN | POLLERR | POLLHUP)) {
            if (!wl_bar_dispatch(app.bar)) break;
        }
        if (app.sess_bus && (fds[FD_SESS_BUS].revents & POLLIN)) {
            while (sd_bus_process(app.sess_bus, NULL) > 0) {}
            if (tray_consume_dirty(app.tray)) dirty = true;
            if (sys_consume_dirty(app.sys)) dirty = true;
        }
        if (fds[FD_SYS_BUS].revents & POLLIN) {
            if (sys_on_sysbus(app.sys)) dirty = true;
        }
        if (fds[FD_UDEV].revents & POLLIN) {
            if (sys_on_udev(app.sys)) dirty = true;
        }
        if (fds[FD_NETLINK].revents & POLLIN) {
            if (sys_on_netlink(app.sys)) dirty = true;
        }
        if (fds[FD_AUDIO].revents & POLLIN) {
            if (audio_on_event(app.audio)) dirty = true;
        }
        if (fds[FD_CLOCK].revents & POLLIN) {
            if (sys_on_clock(app.sys)) dirty = true;
        }
        if (fds[FD_SIG].revents & POLLIN) {
            struct signalfd_siginfo si;
            while (read(sig_fd, &si, sizeof(si)) == (ssize_t)sizeof(si)) {
                int s = (int)si.ssi_signo;
                if (s == SIGINT || s == SIGTERM) {
                    app.running = false;
                } else if (s == SIGHUP) {
                    render_reload_theme(&app.renderer);
                    dirty = true;
                } else if (s == SIGRTMIN + 8) {
                    if (sys_refresh_power_profile(app.sys)) dirty = true;
                } else if (s == SIGRTMIN + 9) {
                    if (sys_refresh_status(app.sys)) dirty = true;
                } else if (s == SIGRTMIN + 10) {
                    if (sys_refresh_vpn(app.sys)) dirty = true;
                } else if (s == SIGRTMIN + 11) {
                    if (sys_refresh_phone(app.sys)) dirty = true;
                }
            }
        }
        if (fds[FD_THEME].revents & POLLIN) {
            char buf[2048] __attribute__((aligned(__alignof__(struct inotify_event))));
            bool reload = false;
            ssize_t nr;
            while ((nr = read(app.theme_inotify_fd, buf, sizeof(buf))) > 0) {
                for (char *p = buf; p < buf + nr; ) {
                    struct inotify_event *ev = (struct inotify_event *)p;
                    if (ev->len > 0 && strcmp(ev->name, "theme.conf") == 0) reload = true;
                    p += sizeof(*ev) + ev->len;
                }
            }
            if (reload) {
                render_reload_theme(&app.renderer);
                dirty = true;
            }
        }

        if (dirty) wl_bar_mark_dirty(app.bar);
    }

    wl_bar_destroy(app.bar);
    tray_destroy(app.tray);
    audio_destroy(app.audio);
    sys_destroy(app.sys);
    if (app.sess_bus) sd_bus_unref(app.sess_bus);
    if (app.theme_inotify_fd >= 0) close(app.theme_inotify_fd);
    if (sig_fd >= 0) close(sig_fd);
    render_destroy(&app.renderer);
    return 0;
}
