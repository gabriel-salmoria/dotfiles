#define _GNU_SOURCE
#include "api.h"
#include "auth.h"
#include "covers.h"
#include "db.h"
#include "ipc.h"
#include "ui.h"
#include "wl_win.h"
#include <curl/curl.h>
#include <errno.h>
#include <malloc.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/timerfd.h>
#include <unistd.h>

static volatile sig_atomic_t g_quit = 0;
static void on_sig(int s) { (void)s; g_quit = 1; }

static void arm_timer_ms(int tfd, int ms, int *cur_ms) {
    if (ms == *cur_ms) return;
    *cur_ms = ms;
    struct itimerspec its = {0};
    if (ms > 0) {
        its.it_value.tv_sec = ms / 1000;
        its.it_value.tv_nsec = (long)(ms % 1000) * 1000000L;
        its.it_interval = its.it_value;
    }
    timerfd_settime(tfd, 0, &its, NULL);
}

int main(void) {
    mallopt(M_ARENA_MAX, 2);
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);

    curl_global_init(CURL_GLOBAL_DEFAULT);

    Auth *auth = auth_create();
    SpotDb *db = db_open();
    if (!auth || !db) {
        fprintf(stderr, "wlspot: failed to initialize auth/db\n");
        return 1;
    }

    ApiClient *api = api_create(auth, db);
    CoverCache *covers = covers_create();
    DaemonIpc *ipc = ipc_create();

    AppUi *ui = ui_create(auth, db, api, covers, ipc);
    WlWin *win = wl_win_create("wlspot", "wlspot", 1040, 660, ui_callbacks(), ui);
    if (!win) {
        fprintf(stderr, "wlspot: failed to open Wayland window\n");
        ui_destroy(ui);
        ipc_destroy(ipc);
        covers_destroy(covers);
        api_destroy(api);
        db_close(db);
        auth_destroy(auth);
        curl_global_cleanup();
        return 1;
    }
    ui_attach_win(ui, win);

    /* Connect to existing wlspot-d or spawn it cleanly on demand */
    ipc_ensure_connected(ipc, true);

    int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    int cur_timer_ms = -1;

    while (!g_quit && wl_win_is_open(win)) {
        wl_win_maybe_render(win);
        wl_win_flush(win);
        arm_timer_ms(tfd, ui_desired_timer_ms(ui), &cur_timer_ms);

        struct pollfd pfds[6] = {
            { .fd = wl_win_get_fd(win),        .events = POLLIN },
            { .fd = wl_win_get_repeat_fd(win), .events = POLLIN },
            { .fd = ipc_get_fd(ipc),           .events = POLLIN },
            { .fd = api_get_fd(api),           .events = POLLIN },
            { .fd = covers_get_fd(covers),     .events = POLLIN },
            { .fd = tfd,                       .events = POLLIN },
        };

        int pr = poll(pfds, 6, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (pfds[0].revents & (POLLIN | POLLERR | POLLHUP)) {
            if (!wl_win_dispatch(win)) break;
        }
        if (pfds[1].revents & POLLIN) {
            wl_win_handle_repeat(win);
        }
        if (pfds[2].revents & (POLLIN | POLLHUP | POLLERR)) {
            if (ipc_read(ipc, ui_player_state(ui))) ui_on_ipc_state(ui);
            IpcMetaEvent mev;
            while (ipc_poll_meta(ipc, &mev)) {
                ui_on_ipc_meta(ui, &mev);
                ipc_meta_free(&mev);
            }
        }
        if (pfds[3].revents & POLLIN) {
            ApiEvent ev;
            while (api_poll_event(api, &ev)) {
                ui_on_api_event(ui, &ev);
                api_event_free(&ev);
            }
        }
        if (pfds[4].revents & POLLIN) {
            if (covers_pump(covers)) ui_on_covers_ready(ui);
        }
        if (pfds[5].revents & POLLIN) {
            uint64_t exp;
            ssize_t _r = read(tfd, &exp, sizeof(exp));
            (void)_r;
            ui_on_timer_tick(ui);
        }
    }

    if (tfd >= 0) close(tfd);
    wl_win_destroy(win);
    ui_destroy(ui);
    ipc_destroy(ipc);
    covers_destroy(covers);
    api_destroy(api);
    db_close(db);
    auth_destroy(auth);
    curl_global_cleanup();
    return 0;
}
