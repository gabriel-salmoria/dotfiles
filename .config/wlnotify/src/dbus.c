#define _GNU_SOURCE
#include "dbus.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>

struct WlnDbus {
    sd_bus *bus;
    sd_bus_slot *fdo_slot;
    sd_bus_slot *vr_slot;
    WlnStore *store;
    WlnDbusCallbacks cb;
    void *ud;
};

/* ---------- org.freedesktop.Notifications v1.2 ---------- */

static int method_get_capabilities(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    sd_bus_message *rep = NULL;
    int r = sd_bus_message_new_method_return(m, &rep);
    if (r < 0) return r;
    r = sd_bus_message_append(rep, "as", 6,
                              "body",
                              "body-markup",
                              "actions",
                              "icon-static",
                              "persistence",
                              "x-canonical-private-synchronous");
    if (r < 0) {
        sd_bus_message_unref(rep);
        return r;
    }
    r = sd_bus_send(sd_bus_message_get_bus(m), rep, NULL);
    sd_bus_message_unref(rep);
    return r;
}

static int method_get_server_info(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    return sd_bus_reply_method_return(m, "ssss", "wlnotify", "void-rose", "1.0", "1.2");
}

static cairo_surface_t *read_image_data_struct(sd_bus_message *m) {
    int32_t w = 0, h = 0, stride = 0, has_alpha = 0, bps = 0, channels = 0;
    if (sd_bus_message_enter_container(m, 'r', "iiibiiay") < 0) return NULL;
    cairo_surface_t *thumb = NULL;
    if (sd_bus_message_read(m, "iiibii", &w, &h, &stride, &has_alpha, &bps, &channels) >= 0) {
        const void *ptr = NULL;
        size_t len = 0;
        if (sd_bus_message_read_array(m, 'y', &ptr, &len) >= 0 && ptr && len > 0) {
            if (bps == 8 && w > 0 && h > 0 && w <= 4096 && h <= 4096 &&
                channels >= 3 && channels <= 4 && stride >= w * channels) {
                size_t min_bytes = (size_t)(h - 1) * (size_t)stride + (size_t)w * (size_t)channels;
                if (len >= min_bytes) {
                    thumb = wln_thumb_from_rgba((const uint8_t *)ptr, w, h, stride,
                                                has_alpha != 0, channels);
                }
            }
        }
    }
    sd_bus_message_exit_container(m);
    return thumb;
}

static bool read_variant_int(sd_bus_message *m, int64_t *out) {
    char type = 0;
    if (sd_bus_message_peek_type(m, &type, NULL) <= 0) return false;
    if (type == 'y') {
        uint8_t v = 0;
        if (sd_bus_message_read(m, "y", &v) >= 0) { *out = v; return true; }
    } else if (type == 'i') {
        int32_t v = 0;
        if (sd_bus_message_read(m, "i", &v) >= 0) { *out = v; return true; }
    } else if (type == 'u') {
        uint32_t v = 0;
        if (sd_bus_message_read(m, "u", &v) >= 0) { *out = v; return true; }
    } else if (type == 'b') {
        int v = 0;
        if (sd_bus_message_read(m, "b", &v) >= 0) { *out = v ? 1 : 0; return true; }
    } else if (type == 'x') {
        int64_t v = 0;
        if (sd_bus_message_read(m, "x", &v) >= 0) { *out = v; return true; }
    } else if (type == 'd') {
        double v = 0.0;
        if (sd_bus_message_read(m, "d", &v) >= 0) { *out = (int64_t)v; return true; }
    }
    sd_bus_message_skip(m, NULL);
    return false;
}

static int method_notify(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    WlnDbus *db = ud;

    const char *app_name = NULL, *app_icon = NULL, *summary = NULL, *body = NULL;
    uint32_t replaces_id = 0;
    int32_t expire_timeout = -1;

    int r = sd_bus_message_read(m, "susss", &app_name, &replaces_id, &app_icon, &summary, &body);
    if (r < 0) return r;

    WlnIncoming in;
    memset(&in, 0, sizeof(in));
    in.app_name = app_name;
    in.summary = summary;
    in.body = body;
    in.icon_name = app_icon;
    in.replaces_id = replaces_id;
    in.urgency = WLN_URG_NORMAL;
    in.progress = -1;

    /* Parse actions array: pairs of (key, label) */
    r = sd_bus_message_enter_container(m, 'a', "s");
    if (r < 0) return r;
    for (;;) {
        const char *akey = NULL, *alabel = NULL;
        int rk = sd_bus_message_read(m, "s", &akey);
        if (rk <= 0) break;
        int rl = sd_bus_message_read(m, "s", &alabel);
        if (rl <= 0) break;
        if (!akey || !akey[0]) continue;
        if (strcmp(akey, "default") == 0) {
            in.has_default_action = true;
        } else if (alabel && alabel[0] && in.nactions < WLN_MAX_ACTIONS) {
            snprintf(in.actions[in.nactions].key, sizeof(in.actions[0].key), "%.47s", akey);
            wln_clean_text(alabel, in.actions[in.nactions].label, sizeof(in.actions[0].label));
            if (in.actions[in.nactions].label[0]) in.nactions++;
        }
    }
    sd_bus_message_exit_container(m);

    /* Parse hints dictionary a{sv} */
    char sync_tag[96] = {0};
    char image_path[512] = {0};
    char desktop_entry[128] = {0};
    cairo_surface_t *img_data = NULL;
    cairo_surface_t *icon_data = NULL;

    r = sd_bus_message_enter_container(m, 'a', "{sv}");
    if (r < 0) return r;
    while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
        const char *hkey = NULL;
        if (sd_bus_message_read(m, "s", &hkey) > 0 && hkey) {
            const char *vcont = NULL;
            if (sd_bus_message_peek_type(m, NULL, &vcont) > 0 &&
                sd_bus_message_enter_container(m, 'v', vcont) >= 0) {
                if (strcmp(hkey, "urgency") == 0) {
                    int64_t v = 1;
                    if (read_variant_int(m, &v)) {
                        if (v <= 0) in.urgency = WLN_URG_LOW;
                        else if (v >= 2) in.urgency = WLN_URG_CRITICAL;
                        else in.urgency = WLN_URG_NORMAL;
                    }
                } else if (strcmp(hkey, "x-canonical-private-synchronous") == 0 ||
                           strcmp(hkey, "synchronous") == 0) {
                    const char *s = NULL;
                    if (vcont && strcmp(vcont, "s") == 0 && sd_bus_message_read(m, "s", &s) >= 0 && s) {
                        snprintf(sync_tag, sizeof(sync_tag), "%.95s", s);
                    } else {
                        sd_bus_message_skip(m, NULL);
                    }
                } else if (strcmp(hkey, "transient") == 0) {
                    int64_t v = 0;
                    if (read_variant_int(m, &v)) in.transient = (v != 0);
                } else if (strcmp(hkey, "resident") == 0) {
                    int64_t v = 0;
                    if (read_variant_int(m, &v)) in.resident = (v != 0);
                } else if (strcmp(hkey, "value") == 0) {
                    int64_t v = -1;
                    if (read_variant_int(m, &v)) {
                        if (v < 0) v = 0;
                        if (v > 100) v = 100;
                        in.progress = (int)v;
                    }
                } else if (strcmp(hkey, "image-data") == 0 || strcmp(hkey, "image_data") == 0) {
                    if (vcont && strcmp(vcont, "(iiibiiay)") == 0) {
                        cairo_surface_t *s = read_image_data_struct(m);
                        if (s) {
                            if (img_data) cairo_surface_destroy(img_data);
                            img_data = s;
                        }
                    } else {
                        sd_bus_message_skip(m, NULL);
                    }
                } else if (strcmp(hkey, "icon_data") == 0) {
                    if (vcont && strcmp(vcont, "(iiibiiay)") == 0) {
                        cairo_surface_t *s = read_image_data_struct(m);
                        if (s) {
                            if (icon_data) cairo_surface_destroy(icon_data);
                            icon_data = s;
                        }
                    } else {
                        sd_bus_message_skip(m, NULL);
                    }
                } else if (strcmp(hkey, "image-path") == 0 || strcmp(hkey, "image_path") == 0) {
                    const char *s = NULL;
                    if (vcont && strcmp(vcont, "s") == 0 && sd_bus_message_read(m, "s", &s) >= 0 && s) {
                        snprintf(image_path, sizeof(image_path), "%.511s", s);
                    } else {
                        sd_bus_message_skip(m, NULL);
                    }
                } else if (strcmp(hkey, "desktop-entry") == 0) {
                    const char *s = NULL;
                    if (vcont && strcmp(vcont, "s") == 0 && sd_bus_message_read(m, "s", &s) >= 0 && s) {
                        snprintf(desktop_entry, sizeof(desktop_entry), "%.127s", s);
                    } else {
                        sd_bus_message_skip(m, NULL);
                    }
                } else {
                    sd_bus_message_skip(m, NULL);
                }
                sd_bus_message_exit_container(m);
            }
        }
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);

    r = sd_bus_message_read(m, "i", &expire_timeout);
    if (r < 0) expire_timeout = -1;
    in.timeout_ms = expire_timeout;

    if (sync_tag[0]) in.sync_tag = sync_tag;
    if ((!in.icon_name || !in.icon_name[0]) && image_path[0]) in.icon_name = image_path;
    if ((!in.icon_name || !in.icon_name[0]) && desktop_entry[0]) in.icon_name = desktop_entry;

    /* Spec v1.2 image priority: image-data > image-path > app_icon > icon_data */
    if (img_data) {
        in.thumb = img_data;
        img_data = NULL;
    } else if (image_path[0]) {
        in.thumb = wln_thumb_from_path(image_path);
    }
    if (!in.thumb && app_icon && app_icon[0]) {
        in.thumb = wln_thumb_from_path(app_icon);
    }
    if (!in.thumb && icon_data) {
        in.thumb = icon_data;
        icon_data = NULL;
    }
    if (img_data) cairo_surface_destroy(img_data);
    if (icon_data) cairo_surface_destroy(icon_data);

    bool vis_changed = false;
    uint32_t id = wln_store_push(db->store, &in, &vis_changed);
    if (vis_changed && db->cb.on_store_changed) {
        db->cb.on_store_changed(db->ud);
    }
    return sd_bus_reply_method_return(m, "u", id);
}

static int method_close_notification(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    WlnDbus *db = ud;
    uint32_t id = 0;
    int r = sd_bus_message_read(m, "u", &id);
    if (r < 0) return r;
    if (wln_store_close_id(db->store, id, WLN_CLOSE_CALL)) {
        if (db->cb.on_store_changed) db->cb.on_store_changed(db->ud);
    }
    return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable fdo_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("GetCapabilities",      "",            "as",   method_get_capabilities,   SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetServerInformation", "",            "ssss", method_get_server_info,    SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Notify",               "susssasa{sv}i","u",   method_notify,             SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("CloseNotification",    "u",           "",     method_close_notification, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("NotificationClosed",   "uu",          0),
    SD_BUS_SIGNAL("ActionInvoked",        "us",          0),
    SD_BUS_VTABLE_END
};

/* ---------- org.voidrose.Notify ---------- */

static void apply_dnd(WlnDbus *db, bool on) {
    if (db->store->dnd == on) return;
    db->store->dnd = on;
    wln_dbus_emit_dnd(db, on);
    if (db->cb.on_dnd_changed) db->cb.on_dnd_changed(db->ud, on);
}

static int vr_get_dnd(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    WlnDbus *db = ud;
    return sd_bus_reply_method_return(m, "b", db->store->dnd ? 1 : 0);
}

static int vr_set_dnd(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    WlnDbus *db = ud;
    int on = 0;
    int r = sd_bus_message_read(m, "b", &on);
    if (r < 0) return r;
    apply_dnd(db, on != 0);
    return sd_bus_reply_method_return(m, "");
}

static int vr_toggle_dnd(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    WlnDbus *db = ud;
    apply_dnd(db, !db->store->dnd);
    return sd_bus_reply_method_return(m, "b", db->store->dnd ? 1 : 0);
}

static int vr_dismiss(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    WlnDbus *db = ud;
    uint32_t id = 0;
    int r = sd_bus_message_read(m, "u", &id);
    if (r < 0) return r;
    bool ch = (id == 0) ? wln_store_dismiss_idx(db->store, 0, WLN_CLOSE_DISMISSED)
                        : wln_store_close_id(db->store, id, WLN_CLOSE_DISMISSED);
    if (ch && db->cb.on_store_changed) db->cb.on_store_changed(db->ud);
    return sd_bus_reply_method_return(m, "");
}

static int vr_dismiss_all(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    WlnDbus *db = ud;
    if (wln_store_dismiss_all(db->store, WLN_CLOSE_DISMISSED)) {
        if (db->cb.on_store_changed) db->cb.on_store_changed(db->ud);
    }
    return sd_bus_reply_method_return(m, "");
}

static int vr_restore(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    WlnDbus *db = ud;
    bool ok = wln_store_restore_latest(db->store);
    if (ok && db->cb.on_store_changed) db->cb.on_store_changed(db->ud);
    return sd_bus_reply_method_return(m, "b", ok ? 1 : 0);
}

static int vr_list_history(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    WlnDbus *db = ud;
    sd_bus_message *rep = NULL;
    int r = sd_bus_message_new_method_return(m, &rep);
    if (r < 0) return r;
    r = sd_bus_message_open_container(rep, 'a', "(ussssxsy)");
    if (r < 0) { sd_bus_message_unref(rep); return r; }

    for (int i = 0; i < db->store->nhistory; i++) {
        const WlnHistEntry *h = &db->store->history[i];
        r = sd_bus_message_append(rep, "(ussssxsy)",
                                  h->id, h->app_name, h->summary, h->body,
                                  h->icon_name, (int64_t)h->created_wall,
                                  h->usb_dev, (uint8_t)h->urgency);
        if (r < 0) break;
    }
    sd_bus_message_close_container(rep);
    if (r >= 0) r = sd_bus_send(sd_bus_message_get_bus(m), rep, NULL);
    sd_bus_message_unref(rep);
    return r;
}

static int vr_remove_history(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    WlnDbus *db = ud;
    uint32_t id = 0;
    int r = sd_bus_message_read(m, "u", &id);
    if (r < 0) return r;
    bool ok = wln_store_remove_history(db->store, id);
    return sd_bus_reply_method_return(m, "b", ok ? 1 : 0);
}

static int vr_clear_history(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    WlnDbus *db = ud;
    wln_store_clear_history(db->store);
    return sd_bus_reply_method_return(m, "");
}

static int vr_reload(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    WlnDbus *db = ud;
    if (db->cb.on_reload) db->cb.on_reload(db->ud);
    return sd_bus_reply_method_return(m, "");
}

static int vr_open_usb(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    WlnDbus *db = ud;
    const char *dev = NULL;
    int r = sd_bus_message_read(m, "s", &dev);
    if (r < 0) return r;
    if (dev && dev[0] && db->cb.on_open_usb) db->cb.on_open_usb(db->ud, dev);
    return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable vr_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("GetDnd",        "",  "b",          vr_get_dnd,        SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SetDnd",        "b", "",           vr_set_dnd,        SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ToggleDnd",     "",  "b",          vr_toggle_dnd,     SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Dismiss",       "u", "",           vr_dismiss,        SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("DismissAll",    "",  "",           vr_dismiss_all,    SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Restore",       "",  "b",          vr_restore,        SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ListHistory",   "",  "a(ussssxsy)",vr_list_history,   SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RemoveHistory", "u", "b",          vr_remove_history, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ClearHistory",  "",  "",           vr_clear_history,  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Reload",        "",  "",           vr_reload,         SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("OpenUsb",       "s", "",           vr_open_usb,       SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("DndChanged",    "b", 0),
    SD_BUS_VTABLE_END
};

/* ---------- Lifecycle & Signals ---------- */

WlnDbus *wln_dbus_create(WlnStore *store, WlnDbusCallbacks cb, void *ud) {
    WlnDbus *db = calloc(1, sizeof(*db));
    if (!db) return NULL;
    db->store = store;
    db->cb = cb;
    db->ud = ud;

    int r = sd_bus_open_user(&db->bus);
    if (r < 0) {
        fprintf(stderr, "wlnotify: failed to connect to user D-Bus: %s\n", strerror(-r));
        free(db);
        return NULL;
    }

    r = sd_bus_add_object_vtable(db->bus, &db->fdo_slot,
                                 "/org/freedesktop/Notifications",
                                 "org.freedesktop.Notifications",
                                 fdo_vtable, db);
    if (r < 0) {
        fprintf(stderr, "wlnotify: failed to register fdo vtable: %s\n", strerror(-r));
        wln_dbus_destroy(db);
        return NULL;
    }

    r = sd_bus_add_object_vtable(db->bus, &db->vr_slot,
                                 "/org/voidrose/Notify",
                                 "org.voidrose.Notify",
                                 vr_vtable, db);
    if (r < 0) {
        fprintf(stderr, "wlnotify: failed to register voidrose vtable: %s\n", strerror(-r));
        wln_dbus_destroy(db);
        return NULL;
    }

    r = sd_bus_request_name(db->bus, "org.freedesktop.Notifications", 0);
    if (r < 0) {
        fprintf(stderr, "wlnotify: failed to claim org.freedesktop.Notifications (another daemon running?): %s\n",
                strerror(-r));
        wln_dbus_destroy(db);
        return NULL;
    }

    r = sd_bus_request_name(db->bus, "org.voidrose.Notify", 0);
    if (r < 0) {
        fprintf(stderr, "wlnotify: warning: could not claim org.voidrose.Notify: %s\n", strerror(-r));
    }

    sd_bus_flush(db->bus);
    return db;
}

void wln_dbus_destroy(WlnDbus *db) {
    if (!db) return;
    if (db->fdo_slot) sd_bus_slot_unref(db->fdo_slot);
    if (db->vr_slot)  sd_bus_slot_unref(db->vr_slot);
    if (db->bus)      sd_bus_flush_close_unref(db->bus);
    free(db);
}

int wln_dbus_get_fd(WlnDbus *db) {
    return (db && db->bus) ? sd_bus_get_fd(db->bus) : -1;
}

int wln_dbus_get_events(WlnDbus *db) {
    return (db && db->bus) ? sd_bus_get_events(db->bus) : 0;
}

void wln_dbus_dispatch(WlnDbus *db) {
    if (!db || !db->bus) return;
    while (sd_bus_process(db->bus, NULL) > 0) {
        /* drain all queued messages */
    }
    sd_bus_flush(db->bus);
}

void wln_dbus_emit_closed(WlnDbus *db, uint32_t id, WlnCloseReason reason) {
    if (!db || !db->bus) return;
    sd_bus_emit_signal(db->bus, "/org/freedesktop/Notifications",
                       "org.freedesktop.Notifications", "NotificationClosed",
                       "uu", id, (uint32_t)reason);
    sd_bus_flush(db->bus);
}

void wln_dbus_emit_action(WlnDbus *db, uint32_t id, const char *action_key) {
    if (!db || !db->bus || !action_key || !action_key[0]) return;
    sd_bus_emit_signal(db->bus, "/org/freedesktop/Notifications",
                       "org.freedesktop.Notifications", "ActionInvoked",
                       "us", id, action_key);
    sd_bus_flush(db->bus);
}

void wln_dbus_emit_dnd(WlnDbus *db, bool dnd) {
    if (!db || !db->bus) return;
    sd_bus_emit_signal(db->bus, "/org/voidrose/Notify",
                       "org.voidrose.Notify", "DndChanged",
                       "b", dnd ? 1 : 0);
    sd_bus_flush(db->bus);
}
