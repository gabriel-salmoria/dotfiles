#define _GNU_SOURCE
#include "covers.h"
#include "render.h"
#include "steam.h"
#include "store.h"
#include "tray.h"
#include "ui.h"
#include "watch.h"
#include "wl_win.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static void get_sock_path(char *out, size_t cap) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) rt = "/tmp";
    snprintf(out, cap, "%s/wlplay.sock", rt);
}

static bool try_send_existing(const char *cmd) {
    char spath[PATH_MAX];
    get_sock_path(spath, sizeof(spath));
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    if (strlen(spath) >= sizeof(sa.sun_path)) return false;
    strcpy(sa.sun_path, spath);

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    bool ok = false;
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0) {
        size_t n = strlen(cmd);
        if (write(fd, cmd, n) == (ssize_t)n) ok = true;
    }
    close(fd);
    return ok;
}

static int create_ipc_server(void) {
    char spath[PATH_MAX];
    get_sock_path(spath, sizeof(spath));
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    if (strlen(spath) >= sizeof(sa.sun_path)) return -1;
    strcpy(sa.sun_path, spath);

    unlink(spath);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(fd, 8) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void cleanup_ipc_server(int fd) {
    if (fd >= 0) {
        close(fd);
        char spath[PATH_MAX];
        get_sock_path(spath, sizeof(spath));
        unlink(spath);
    }
}

typedef struct {
    UiApp *ui;
    WlWin *win;
    SteamState *st;
    Tray *tray;
    bool quit_all;
} AppCtx;

static void on_tray_open(void *ud) {
    (void)ud;
    tray_focus_or_spawn_ui();
}

static void on_tray_launch(uint32_t appid, void *ud) {
    AppCtx *ctx = ud;
    ui_launch_appid(ctx->ui, appid);
}

static void on_tray_store(void *ud) {
    AppCtx *ctx = ud;
    steam_uri_action(ctx->st, "steam://open/main", false);
    ui_toast(ctx->ui, "Opening Steam Store...");
}

static void on_tray_shutdown(void *ud) {
    AppCtx *ctx = ud;
    steam_shutdown();
    ui_toast(ctx->ui, "Shutting down Steam...");
}

static void on_tray_quit(void *ud) {
    AppCtx *ctx = ud;
    ctx->quit_all = true;
    ui_request_quit(ctx->ui);
    if (ctx->win) wl_win_close(ctx->win);
}

static void spawn_tray_daemon_detached(void) {
    char self_exe[PATH_MAX] = {0};
    ssize_t n = readlink("/proc/self/exe", self_exe, sizeof(self_exe) - 1);
    if (n <= 0) return;
    self_exe[n] = '\0';
    pid_t pid = fork();
    if (pid == 0) {
        pid_t g = fork();
        if (g > 0) _exit(0);
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        execl(self_exe, self_exe, "--tray", (char *)NULL);
        _exit(127);
    }
    if (pid > 0) { int wst = 0; waitpid(pid, &wst, 0); }
}

static void print_usage(void) {
    fprintf(stderr,
            "Usage: wlplay [OPTIONS]\n"
            "  --watch <appid> [--no-autoclose] Steam game trim & Cloud-safe watcher\n"
            "  --tray                           Lightweight tray-only resident mode\n"
            "  --launch <appid>                 Launch game via existing or direct session\n"
            "  --render-shot <png> <view> [W H] Offscreen PNG render for design audit\n"
            "  --selftest                       Verify local Steam parsing & exit\n");
}

static int run_selftest(void) {
    SteamState st;
    if (!steam_init(&st)) {
        fprintf(stderr, "selftest: steam_init failed\n");
        return 1;
    }
    int installed = 0, favorites = 0, with_art = 0, with_ach = 0;
    for (size_t i = 0; i < st.game_count; i++) {
        if (st.games[i].is_installed) installed++;
        if (st.games[i].is_favorite) favorites++;
        if (st.games[i].cover_path[0]) with_art++;
        if (st.games[i].ach_total > 0) with_ach++;
    }
    printf("wlplay selftest OK:\n");
    printf("  user: %s (%s, account=%u, avatar=%s)\n",
           st.persona_name, st.account_name, st.account_id, st.avatar_path[0] ? "yes" : "no");
    printf("  games: %zu total, %d installed, %d favorites, %d with art, %d with ach progress\n",
           st.game_count, installed, favorites, with_art, with_ach);
    printf("  collections: %zu\n", st.col_count);
    printf("  protons: %zu (runtime_v4=%s)\n", st.proton_count, st.runtime_v4_entry[0] ? "yes" : "no");
    for (size_t i = 0; i < st.proton_count; i++) {
        printf("    - %s (%s)\n", st.protons[i].name, st.protons[i].proton_bin);
    }
    for (size_t i = 0; i < st.game_count; i++) {
        if (st.games[i].is_installed) {
            GameDetail d;
            steam_load_detail(&st, &st.games[i], &d);
            printf("  installed[%u]: %s | lin=%s | win=%s | achs=%zu (%d/%d) | pfx=%llu | shader=%llu\n",
                   st.games[i].appid, st.games[i].name,
                   st.games[i].exe_linux, st.games[i].exe_win,
                   d.ach_count, d.ach_unlocked, d.ach_total,
                   (unsigned long long)d.compatdata_bytes,
                   (unsigned long long)d.shadercache_bytes);
            steam_detail_free(&d);
        }
    }
    steam_free(&st);
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--steam-cg-exec") == 0) {
        return steam_cg_exec(argc - 2, argv + 2);
    }

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage();
            return 0;
        }
        if (strcmp(argv[i], "--selftest") == 0) {
            return run_selftest();
        }
        if (strcmp(argv[i], "--watch") == 0 && i + 1 < argc) {
            uint32_t appid = (uint32_t)strtoul(argv[i + 1], NULL, 10);
            bool auto_close = true;
            for (int j = 1; j < argc; j++) {
                if (strcmp(argv[j], "--no-autoclose") == 0) auto_close = false;
            }
            return watch_run(appid, auto_close);
        }
        if (strcmp(argv[i], "--tray") == 0) {
            return tray_daemon_run();
        }
        if (strcmp(argv[i], "--launch") == 0 && i + 1 < argc) {
            uint32_t appid = (uint32_t)strtoul(argv[i + 1], NULL, 10);
            char cmd[64];
            snprintf(cmd, sizeof(cmd), "LAUNCH %u\n", appid);
            if (try_send_existing(cmd)) return 0;
            SteamState st;
            if (!steam_init(&st)) return 1;
            Game *g = steam_find_game(&st, appid);
            char err[192] = {0};
            bool ok = g && steam_launch_game(&st, g, err, sizeof(err));
            if (!ok) fprintf(stderr, "wlplay: launch failed: %s\n", err[0] ? err : "unknown game");
            steam_free(&st);
            return ok ? 0 : 1;
        }
        if (strcmp(argv[i], "--render-shot") == 0 && i + 2 < argc) {
            const char *out_png = argv[i + 1];
            const char *view = argv[i + 2];
            int w = 1280, h = 800;
            if (i + 4 < argc) {
                w = atoi(argv[i + 3]);
                h = atoi(argv[i + 4]);
            }
            if (w < 640) w = 640;
            if (h < 420) h = 420;

            SteamState st;
            if (!steam_init(&st)) return 1;
            Renderer r;
            if (!renderer_init(&r)) { steam_free(&st); return 1; }
            CoverCache *cc = covers_create();
            StoreClient *sc = store_create(st.config_dir, st.steamid64);
            UiApp *ui = ui_create(&st, sc, &r, cc);
            bool ok = ui && ui_render_shot(ui, out_png, view, w, h, 1.25);
            ui_destroy(ui);
            store_destroy(sc);
            covers_destroy(cc);
            renderer_destroy(&r);
            steam_free(&st);
            return ok ? 0 : 1;
        }
    }

    /* Single-instance check: focus existing GUI if already open */
    if (try_send_existing("SHOW\n")) {
        tray_focus_or_spawn_ui();
        return 0;
    }

    SteamState st;
    if (!steam_init(&st)) {
        fprintf(stderr, "wlplay: failed to initialize Steam state\n");
        return 1;
    }

    Renderer r;
    if (!renderer_init(&r)) {
        steam_free(&st);
        return 1;
    }

    CoverCache *cc = covers_create();
    StoreClient *sc = store_create(st.config_dir, st.steamid64);
    UiApp *ui = ui_create(&st, sc, &r, cc);
    if (!ui) {
        store_destroy(sc);
        covers_destroy(cc);
        renderer_destroy(&r);
        steam_free(&st);
        return 1;
    }

    WlWin *win = wl_win_create("wlplay", "wlplay", 1180, 740, ui_get_callbacks(), ui);
    if (!win) {
        fprintf(stderr, "wlplay: failed to create Wayland window\n");
        ui_destroy(ui);
        store_destroy(sc);
        covers_destroy(cc);
        renderer_destroy(&r);
        steam_free(&st);
        return 1;
    }

    AppCtx actx = { .ui = ui, .win = win, .st = &st, .tray = NULL, .quit_all = false };
    TrayCallbacks tcb = {
        .on_open = on_tray_open,
        .on_launch_game = on_tray_launch,
        .on_open_store = on_tray_store,
        .on_shutdown_steam = on_tray_shutdown,
        .on_quit = on_tray_quit,
    };
    Tray *tray = tray_create(&st, &tcb, &actx);
    actx.tray = tray;
    ui_attach_window(ui, win, tray);

    int ipc_fd = create_ipc_server();

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGCHLD);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    int sfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);

    int ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (ifd >= 0) {
        char logs_dir[PATH_MAX + 16], sa_dir[PATH_MAX + 16];
        snprintf(logs_dir, sizeof(logs_dir), "%s/logs", st.steam_root);
        snprintf(sa_dir, sizeof(sa_dir), "%s/steamapps", st.steam_root);
        inotify_add_watch(ifd, logs_dir, IN_MODIFY | IN_CREATE | IN_MOVED_TO);
        inotify_add_watch(ifd, sa_dir, IN_MODIFY | IN_CREATE | IN_MOVED_TO);
        inotify_add_watch(ifd, st.steam_root, IN_CREATE | IN_DELETE | IN_MOVED_TO);
    }

    while (wl_win_is_open(win) && !ui_should_quit(ui)) {
        wl_win_maybe_render(win);
        wl_win_flush(win);
        if (tray) tray_process(tray);

        struct pollfd fds[8];
        int nfds = 0;
        int i_wl = -1, i_rep = -1, i_cov = -1, i_st = -1, i_tray = -1, i_ipc = -1, i_sig = -1, i_ino = -1;

        int wfd = wl_win_get_fd(win);
        if (wfd >= 0) { i_wl = nfds; fds[nfds++] = (struct pollfd){ .fd = wfd, .events = POLLIN }; }
        int rfd = wl_win_get_repeat_fd(win);
        if (rfd >= 0) { i_rep = nfds; fds[nfds++] = (struct pollfd){ .fd = rfd, .events = POLLIN }; }
        int cfd = covers_get_fd(cc);
        if (cfd >= 0) { i_cov = nfds; fds[nfds++] = (struct pollfd){ .fd = cfd, .events = POLLIN }; }
        int stfd = store_get_fd(sc);
        if (stfd >= 0) { i_st = nfds; fds[nfds++] = (struct pollfd){ .fd = stfd, .events = POLLIN }; }
        int tfd = tray ? tray_get_fd(tray) : -1;
        if (tfd >= 0) { i_tray = nfds; fds[nfds++] = (struct pollfd){ .fd = tfd, .events = POLLIN }; }
        if (ipc_fd >= 0) { i_ipc = nfds; fds[nfds++] = (struct pollfd){ .fd = ipc_fd, .events = POLLIN }; }
        if (sfd >= 0) { i_sig = nfds; fds[nfds++] = (struct pollfd){ .fd = sfd, .events = POLLIN }; }
        if (ifd >= 0) { i_ino = nfds; fds[nfds++] = (struct pollfd){ .fd = ifd, .events = POLLIN }; }

        int timeout_ms = ui_next_timeout_ms(ui);
        int pr = poll(fds, (nfds_t)nfds, timeout_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (i_sig >= 0 && (fds[i_sig].revents & POLLIN)) {
            struct signalfd_siginfo si;
            while (read(sfd, &si, sizeof(si)) == (ssize_t)sizeof(si)) {
                if (si.ssi_signo == SIGTERM || si.ssi_signo == SIGINT) {
                    actx.quit_all = true;
                    wl_win_close(win);
                } else if (si.ssi_signo == SIGCHLD) {
                    if (steam_poll_live(&st)) {
                        ui_on_live_update(ui);
                        if (tray) tray_sync(tray, &st);
                    }
                }
            }
        }

        if (i_wl >= 0 && (fds[i_wl].revents & (POLLIN | POLLERR | POLLHUP))) {
            if (!wl_win_dispatch(win)) break;
        }
        if (i_rep >= 0 && (fds[i_rep].revents & POLLIN)) {
            wl_win_handle_repeat(win);
        }
        if (i_cov >= 0 && (fds[i_cov].revents & POLLIN)) {
            if (covers_pump(cc)) wl_win_request_redraw(win);
        }
        if (i_st >= 0 && (fds[i_st].revents & POLLIN)) {
            char smsg[224] = {0};
            if (store_pump(sc, smsg, sizeof(smsg)) || smsg[0]) {
                ui_on_store_update(ui, smsg[0] ? smsg : NULL);
            }
        }
        if (i_tray >= 0 && (fds[i_tray].revents & (POLLIN | POLLERR | POLLHUP))) {
            tray_process(tray);
        }
        if (i_ino >= 0 && (fds[i_ino].revents & POLLIN)) {
            char ibuf[4096];
            while (read(ifd, ibuf, sizeof(ibuf)) > 0) {}
            if (steam_poll_live(&st)) {
                ui_on_live_update(ui);
                if (tray) tray_sync(tray, &st);
            }
        }
        if (i_ipc >= 0 && (fds[i_ipc].revents & POLLIN)) {
            int c = accept4(ipc_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (c >= 0) {
                char buf[128] = {0};
                ssize_t n = read(c, buf, sizeof(buf) - 1);
                close(c);
                if (n > 0) {
                    if (strncmp(buf, "QUIT", 4) == 0) {
                        actx.quit_all = true;
                        wl_win_close(win);
                    } else if (strncmp(buf, "LAUNCH ", 7) == 0) {
                        uint32_t id = (uint32_t)strtoul(buf + 7, NULL, 10);
                        ui_launch_appid(ui, id);
                    } else if (strncmp(buf, "SHOW", 4) == 0) {
                        wl_win_request_redraw(win);
                    }
                }
            }
        }

        if (ui_tick_timers(ui)) {
            if (tray) tray_sync(tray, &st);
        }
    }

    bool keep_tray = st.config.keep_in_tray && !actx.quit_all;

    if (ifd >= 0) close(ifd);
    if (sfd >= 0) close(sfd);
    cleanup_ipc_server(ipc_fd);
    tray_destroy(tray);
    wl_win_destroy(win);
    ui_destroy(ui);
    store_destroy(sc);
    covers_destroy(cc);
    renderer_destroy(&r);
    steam_free(&st);

    /* If optional keep_in_tray is enabled and user only closed the window (not Quit),
     * hand off to lightweight ~1.5 MiB zero-Wayland tray daemon! */
    if (keep_tray) spawn_tray_daemon_detached();
    return 0;
}
