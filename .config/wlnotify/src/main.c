#define _GNU_SOURCE
#include "dbus.h"
#include "render.h"
#include "store.h"
#include "udev_usb.h"
#include "wl_layer.h"

#include <errno.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <wayland-client.h>

static volatile sig_atomic_t g_quit = 0;
static volatile sig_atomic_t g_reload = 0;

static void on_sig_term(int sig) { (void)sig; g_quit = 1; }
static void on_sig_hup(int sig)  { (void)sig; g_reload = 1; }

typedef struct {
    WlnStore store;
    WlnRender *render;
    WlnDbus *dbus;
    WlnLayer *layer;
    WlnUsb *usb;
    int timer_fd;
    WlnHit hover;
} App;

static void arm_timer(App *app) {
    if (app->timer_fd < 0) return;
    int64_t next_ms = wln_store_next_timeout_ms(&app->store, wln_now_mono_ms());
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    if (next_ms > 0) {
        its.it_value.tv_sec = next_ms / 1000;
        its.it_value.tv_nsec = (next_ms % 1000) * 1000000LL;
    }
    timerfd_settime(app->timer_fd, 0, &its, NULL);
}

static void sync_all(App *app) {
    if (wln_store_visible_count(&app->store) == 0) {
        app->hover.kind = WLN_HIT_NONE;
        app->hover.vis_idx = -1;
        app->hover.action_idx = -1;
    }
    wln_layer_sync(app->layer, app->hover);
    arm_timer(app);
}

/* ---------- Store / D-Bus / USB / Layer Callbacks ---------- */

static void on_store_closed(void *ud, uint32_t id, WlnCloseReason reason) {
    App *app = ud;
    if (app->dbus) wln_dbus_emit_closed(app->dbus, id, reason);
}

static void on_dbus_store_changed(void *ud) {
    App *app = ud;
    sync_all(app);
}

static void on_dbus_dnd_changed(void *ud, bool dnd) {
    (void)ud;
    (void)dnd;
}

static void on_dbus_reload(void *ud) {
    App *app = ud;
    wln_render_reload_theme(app->render);
    wln_layer_redraw(app->layer, app->hover);
}

static void on_dbus_open_usb(void *ud, const char *devname) {
    (void)ud;
    wln_usb_open(devname);
}

static void on_usb_notify(void *ud, WlnIncoming *in) {
    App *app = ud;
    bool vis_changed = false;
    wln_store_push(&app->store, in, &vis_changed);
    if (vis_changed) sync_all(app);
}

static void on_layer_hover(void *ud, WlnHit hit) {
    App *app = ud;
    app->hover = hit;
    int hov_idx = (hit.kind != WLN_HIT_NONE) ? hit.vis_idx : -1;
    wln_store_set_hover(&app->store, hov_idx, wln_now_mono_ms());
    wln_layer_redraw(app->layer, app->hover);
    arm_timer(app);
}

static void on_layer_click(void *ud, WlnHit hit, uint32_t button) {
    App *app = ud;
    if (button == BTN_MIDDLE) {
        if (wln_store_dismiss_all(&app->store, WLN_CLOSE_DISMISSED)) sync_all(app);
        return;
    }

    WlnNotif *n = wln_store_visible_at(&app->store, hit.vis_idx);
    if (!n) return;
    uint32_t id = n->id;
    bool resident = n->resident;
    char usb_dev[64];
    snprintf(usb_dev, sizeof(usb_dev), "%.63s", n->usb_dev);

    if (button == BTN_RIGHT || hit.kind == WLN_HIT_CLOSE) {
        wln_store_close_id(&app->store, id, WLN_CLOSE_DISMISSED);
        sync_all(app);
        return;
    }

    if (button == BTN_LEFT) {
        if (hit.kind == WLN_HIT_ACTION && hit.action_idx >= 0 && hit.action_idx < n->nactions) {
            char akey[48];
            snprintf(akey, sizeof(akey), "%.47s", n->actions[hit.action_idx].key);
            if (usb_dev[0] && strcmp(akey, "open") == 0) {
                wln_usb_open(usb_dev);
            } else {
                wln_dbus_emit_action(app->dbus, id, akey);
            }
            if (!resident) {
                wln_store_close_id(&app->store, id, WLN_CLOSE_DISMISSED);
                sync_all(app);
            }
            return;
        }

        /* Body left-click: open USB if internal, invoke default action if present, else dismiss */
        if (usb_dev[0]) {
            wln_usb_open(usb_dev);
            wln_store_close_id(&app->store, id, WLN_CLOSE_DISMISSED);
            sync_all(app);
        } else if (n->has_default_action) {
            wln_dbus_emit_action(app->dbus, id, "default");
            if (!resident) {
                wln_store_close_id(&app->store, id, WLN_CLOSE_DISMISSED);
                sync_all(app);
            }
        } else {
            wln_store_close_id(&app->store, id, WLN_CLOSE_DISMISSED);
            sync_all(app);
        }
    }
}

/* ---------- Main Single-Threaded Poll Loop ---------- */

int main(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sig_term;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sa.sa_handler = on_sig_hup;
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    App app;
    memset(&app, 0, sizeof(app));
    app.timer_fd = -1;
    app.hover.vis_idx = -1;
    app.hover.action_idx = -1;

    wln_store_init(&app.store, on_store_closed, &app);

    app.render = wln_render_create();
    if (!app.render) return 1;

    WlnLayerCallbacks lcb = {
        .on_hover = on_layer_hover,
        .on_click = on_layer_click,
    };
    app.layer = wln_layer_create(&app.store, app.render, lcb, &app);
    if (!app.layer) {
        wln_render_destroy(app.render);
        wln_store_free(&app.store);
        return 1;
    }

    WlnDbusCallbacks dcb = {
        .on_store_changed = on_dbus_store_changed,
        .on_dnd_changed   = on_dbus_dnd_changed,
        .on_reload        = on_dbus_reload,
        .on_open_usb      = on_dbus_open_usb,
    };
    app.dbus = wln_dbus_create(&app.store, dcb, &app);
    if (!app.dbus) {
        wln_layer_destroy(app.layer);
        wln_render_destroy(app.render);
        wln_store_free(&app.store);
        return 1;
    }

    /* Passive USB storage monitor (non-fatal if udev unavailable) */
    app.usb = wln_usb_create(on_usb_notify, &app);
    app.timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);

    while (!g_quit && wln_layer_is_alive(app.layer)) {
        if (g_reload) {
            g_reload = 0;
            wln_render_reload_theme(app.render);
            wln_layer_redraw(app.layer, app.hover);
        }

        /* Always drain sd-bus rqueue before querying sd_bus_get_events() */
        wln_dbus_dispatch(app.dbus);

        if (!wln_layer_prepare_read(app.layer)) break;

        struct pollfd pfds[4];
        pfds[0].fd = wln_layer_get_fd(app.layer);
        pfds[0].events = POLLIN;
        pfds[1].fd = wln_dbus_get_fd(app.dbus);
        pfds[1].events = (short)wln_dbus_get_events(app.dbus);
        pfds[2].fd = app.usb ? wln_usb_get_fd(app.usb) : -1;
        pfds[2].events = POLLIN;
        pfds[3].fd = app.timer_fd;
        pfds[3].events = POLLIN;

        int pr = poll(pfds, 4, -1);
        if (pr < 0) {
            wln_layer_cancel_read(app.layer);
            if (errno == EINTR) continue;
            break;
        }

        if (pfds[0].revents & POLLIN) {
            wln_layer_dispatch(app.layer);
        } else {
            wln_layer_cancel_read(app.layer);
        }

        if (pfds[1].revents) {
            wln_dbus_dispatch(app.dbus);
        }
        if (pfds[2].fd >= 0 && (pfds[2].revents & POLLIN)) {
            wln_usb_dispatch(app.usb);
        }
        if (pfds[3].fd >= 0 && (pfds[3].revents & POLLIN)) {
            uint64_t exp = 0;
            ssize_t r = read(app.timer_fd, &exp, sizeof(exp));
            (void)r;
            if (wln_store_expire(&app.store, wln_now_mono_ms())) {
                sync_all(&app);
            } else {
                arm_timer(&app);
            }
        }
        if (pfds[0].revents & (POLLERR | POLLHUP)) break;
    }

    if (app.timer_fd >= 0) close(app.timer_fd);
    wln_usb_destroy(app.usb);
    wln_dbus_destroy(app.dbus);
    wln_layer_destroy(app.layer);
    wln_render_destroy(app.render);
    wln_store_free(&app.store);
    return 0;
}
