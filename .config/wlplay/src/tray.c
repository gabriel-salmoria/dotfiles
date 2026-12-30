#define _GNU_SOURCE
#include "tray.h"

#include <cairo.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <unistd.h>
#include <yyjson.h>

#define ICON_SZ 24
#define MAX_RECENT_MENU 5

typedef struct {
    uint32_t appid;
    char name[96];
} RecentItem;

struct Tray {
    sd_bus *bus;
    sd_bus_slot *sni_slot;
    sd_bus_slot *menu_slot;
    sd_bus_slot *owner_slot;
    int lock_fd;

    TrayCallbacks cb;
    void *ud;

    bool steam_running;
    bool active_signal; /* true when playing or downloading -> rose indicator dot */
    char status_line[128];
    RecentItem recent[MAX_RECENT_MENU];
    int recent_count;
    uint32_t menu_rev;

    uint8_t icon_argb[ICON_SZ * ICON_SZ * 4];
};

static void safe_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* Render a crisp 24x24 Void Rose monochrome gamepad glyph (with optional rose active dot)
 * into big-endian non-premultiplied ARGB bytes for StatusNotifierItem IconPixmap. */
static void render_tray_icon(uint8_t out[ICON_SZ * ICON_SZ * 4], bool active_dot) {
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, ICON_SZ, ICON_SZ);
    cairo_t *cr = cairo_create(surf);

    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    /* Rounded gamepad silhouette in #e4e4e7 */
    cairo_set_source_rgba(cr, 0xe4 / 255.0, 0xe4 / 255.0, 0xe7 / 255.0, 1.0);
    cairo_set_line_width(cr, 1.75);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    /* Controller body outline */
    cairo_new_path(cr);
    cairo_move_to(cr, 6.2, 6.5);
    cairo_line_to(cr, 17.8, 6.5);
    cairo_curve_to(cr, 20.6, 6.5, 22.0, 8.8, 22.0, 12.2);
    cairo_curve_to(cr, 22.0, 16.2, 20.6, 18.6, 18.6, 18.6);
    cairo_curve_to(cr, 17.0, 18.6, 16.0, 16.5, 14.4, 15.8);
    cairo_line_to(cr, 9.6, 15.8);
    cairo_curve_to(cr, 8.0, 16.5, 7.0, 18.6, 5.4, 18.6);
    cairo_curve_to(cr, 3.4, 18.6, 2.0, 16.2, 2.0, 12.2);
    cairo_curve_to(cr, 2.0, 8.8, 3.4, 6.5, 6.2, 6.5);
    cairo_close_path(cr);
    cairo_stroke(cr);

    /* D-pad left */
    cairo_set_line_width(cr, 1.6);
    cairo_move_to(cr, 6.2, 11.4); cairo_line_to(cr, 9.6, 11.4);
    cairo_move_to(cr, 7.9, 9.7);  cairo_line_to(cr, 7.9, 13.1);
    cairo_stroke(cr);

    /* Two face buttons right */
    cairo_arc(cr, 15.6, 12.3, 1.15, 0, 2 * M_PI); cairo_fill(cr);
    cairo_arc(cr, 18.0, 10.4, 1.15, 0, 2 * M_PI); cairo_fill(cr);

    /* Live Void Rose indicator dot when playing/downloading */
    if (active_dot) {
        cairo_set_source_rgba(cr, 0x09 / 255.0, 0x09 / 255.0, 0x0b / 255.0, 1.0);
        cairo_arc(cr, 19.6, 4.4, 3.8, 0, 2 * M_PI);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, 0xf4 / 255.0, 0x72 / 255.0, 0xb6 / 255.0, 1.0);
        cairo_arc(cr, 19.6, 4.4, 2.6, 0, 2 * M_PI);
        cairo_fill(cr);
    }

    cairo_surface_flush(surf);
    const unsigned char *data = cairo_image_surface_get_data(surf);
    int stride = cairo_image_surface_get_stride(surf);

    for (int y = 0; y < ICON_SZ; y++) {
        const uint32_t *row = (const uint32_t *)(data + y * stride);
        for (int x = 0; x < ICON_SZ; x++) {
            uint32_t px = row[x];
            uint32_t a = (px >> 24) & 0xffu;
            uint32_t r = (px >> 16) & 0xffu;
            uint32_t g = (px >> 8) & 0xffu;
            uint32_t b = px & 0xffu;
            if (a > 0 && a < 255) {
                r = (r * 255u) / a; if (r > 255u) r = 255u;
                g = (g * 255u) / a; if (g > 255u) g = 255u;
                b = (b * 255u) / a; if (b > 255u) b = 255u;
            }
            size_t idx = ((size_t)y * ICON_SZ + (size_t)x) * 4;
            out[idx + 0] = (uint8_t)a;
            out[idx + 1] = (uint8_t)r;
            out[idx + 2] = (uint8_t)g;
            out[idx + 3] = (uint8_t)b;
        }
    }
    cairo_destroy(cr);
    cairo_surface_destroy(surf);
}

/* ---------- Focus / Spawn Helper ---------- */

static bool try_send_ui_show(void) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return false;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof(sa.sun_path), "%s/wlplay.sock", rt);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    bool ok = false;
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0) {
        const char *msg = "SHOW\n";
        if (write(fd, msg, strlen(msg)) > 0) ok = true;
    }
    close(fd);
    return ok;
}

void tray_focus_or_spawn_ui(void) {
    /* First try jumping to an existing wlplay window on MangoWM */
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) == 0) {
        pid_t pid = fork();
        if (pid == 0) {
            close(pfd[0]);
            dup2(pfd[1], STDOUT_FILENO);
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) { dup2(dn, STDIN_FILENO); dup2(dn, STDERR_FILENO); if (dn > 2) close(dn); }
            close(pfd[1]);
            execlp("mmsg", "mmsg", "get", "all-clients", (char *)NULL);
            _exit(127);
        }
        close(pfd[1]);
        if (pid > 0) {
            char buf[32768];
            size_t len = 0;
            ssize_t r;
            while (len + 1 < sizeof(buf) && (r = read(pfd[0], buf + len, sizeof(buf) - 1 - len)) > 0)
                len += (size_t)r;
            buf[len] = '\0';
            close(pfd[0]);
            int wst = 0;
            waitpid(pid, &wst, 0);

            yyjson_doc *doc = yyjson_read(buf, len, 0);
            if (doc) {
                yyjson_val *root = yyjson_doc_get_root(doc);
                yyjson_val *cls = yyjson_obj_get(root, "clients");
                if (yyjson_is_arr(cls)) {
                    size_t idx, max;
                    yyjson_val *cl;
                    yyjson_arr_foreach(cls, idx, max, cl) {
                        const char *aid = yyjson_get_str(yyjson_obj_get(cl, "appid"));
                        if (aid && strcmp(aid, "wlplay") == 0) {
                            yyjson_val *tags = yyjson_obj_get(cl, "tags");
                            yyjson_val *t0 = yyjson_is_arr(tags) ? yyjson_arr_get_first(tags) : NULL;
                            if (t0 && (yyjson_is_uint(t0) || yyjson_is_int(t0))) {
                                char arg[48];
                                snprintf(arg, sizeof(arg), "view,%llu", (unsigned long long)yyjson_get_uint(t0));
                                pid_t fp = fork();
                                if (fp == 0) {
                                    int dn = open("/dev/null", O_RDWR);
                                    if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
                                    execlp("mmsg", "mmsg", "dispatch", arg, (char *)NULL);
                                    _exit(127);
                                }
                                if (fp > 0) waitpid(fp, &wst, 0);
                                yyjson_doc_free(doc);
                                return;
                            }
                        }
                    }
                }
                yyjson_doc_free(doc);
            }
        } else {
            close(pfd[0]);
        }
    }

    if (try_send_ui_show()) return;

    /* Spawn wlplay UI detached */
    char self_exe[PATH_MAX] = {0};
    ssize_t n = readlink("/proc/self/exe", self_exe, sizeof(self_exe) - 1);
    if (n > 0) self_exe[n] = '\0';
    else safe_copy(self_exe, sizeof(self_exe), "wlplay");

    pid_t pid = fork();
    if (pid == 0) {
        pid_t g = fork();
        if (g > 0) _exit(0);
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        execl(self_exe, self_exe, (char *)NULL);
        execlp("wlplay", "wlplay", (char *)NULL);
        _exit(127);
    }
    if (pid > 0) { int wst = 0; waitpid(pid, &wst, 0); }
}

/* ---------- SNI D-Bus Methods & Properties ---------- */

static int sni_activate(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    Tray *t = ud;
    int32_t x = 0, y = 0;
    sd_bus_message_read(m, "ii", &x, &y);
    if (t->cb.on_open) t->cb.on_open(t->ud);
    else tray_focus_or_spawn_ui();
    return sd_bus_reply_method_return(m, "");
}

static int sni_noop_ii(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    int32_t x = 0, y = 0;
    sd_bus_message_read(m, "ii", &x, &y);
    return sd_bus_reply_method_return(m, "");
}

static int sni_scroll(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    int32_t d = 0;
    const char *o = NULL;
    sd_bus_message_read(m, "is", &d, &o);
    return sd_bus_reply_method_return(m, "");
}

static int sni_prop_str(sd_bus *b, const char *p, const char *i, const char *prop,
                        sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)b; (void)p; (void)i; (void)ud; (void)err;
    const char *v = "";
    if (strcmp(prop, "Category") == 0) v = "ApplicationStatus";
    else if (strcmp(prop, "Id") == 0) v = "wlplay";
    else if (strcmp(prop, "Title") == 0) v = "wlplay";
    else if (strcmp(prop, "Status") == 0) v = "Active";
    return sd_bus_message_append(reply, "s", v);
}

static int sni_prop_bool_false(sd_bus *b, const char *p, const char *i, const char *prop,
                               sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)b; (void)p; (void)i; (void)prop; (void)ud; (void)err;
    return sd_bus_message_append(reply, "b", 0);
}

static int sni_prop_menu(sd_bus *b, const char *p, const char *i, const char *prop,
                         sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)b; (void)p; (void)i; (void)prop; (void)ud; (void)err;
    return sd_bus_message_append(reply, "o", "/MenuBar");
}

static int sni_prop_icon_pixmap(sd_bus *b, const char *p, const char *i, const char *prop,
                                sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)b; (void)p; (void)i; (void)prop; (void)err;
    Tray *t = ud;
    int r = sd_bus_message_open_container(reply, 'a', "(iiay)");
    if (r < 0) return r;
    r = sd_bus_message_open_container(reply, 'r', "iiay");
    if (r < 0) return r;
    r = sd_bus_message_append(reply, "ii", ICON_SZ, ICON_SZ);
    if (r < 0) return r;
    r = sd_bus_message_append_array(reply, 'y', t->icon_argb, sizeof(t->icon_argb));
    if (r < 0) return r;
    r = sd_bus_message_close_container(reply);
    if (r < 0) return r;
    return sd_bus_message_close_container(reply);
}

static const sd_bus_vtable sni_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Activate", "ii", "", sni_activate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SecondaryActivate", "ii", "", sni_noop_ii, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ContextMenu", "ii", "", sni_noop_ii, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Scroll", "is", "", sni_scroll, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("Category", "s", sni_prop_str, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Id", "s", sni_prop_str, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Title", "s", sni_prop_str, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status", "s", sni_prop_str, 0, 0),
    SD_BUS_PROPERTY("IconName", "s", sni_prop_str, 0, 0),
    SD_BUS_PROPERTY("IconThemePath", "s", sni_prop_str, 0, 0),
    SD_BUS_PROPERTY("IconPixmap", "a(iiay)", sni_prop_icon_pixmap, 0, 0),
    SD_BUS_PROPERTY("ItemIsMenu", "b", sni_prop_bool_false, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Menu", "o", sni_prop_menu, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_SIGNAL("NewIcon", "", 0),
    SD_BUS_SIGNAL("NewStatus", "s", 0),
    SD_BUS_VTABLE_END
};

/* ---------- com.canonical.dbusmenu ---------- */

static int append_menu_item(sd_bus_message *reply, int32_t id, const char *label, bool enabled, bool is_sep) {
    int r = sd_bus_message_open_container(reply, 'v', "(ia{sv}av)");
    if (r < 0) return r;
    r = sd_bus_message_open_container(reply, 'r', "ia{sv}av");
    if (r < 0) return r;
    r = sd_bus_message_append(reply, "i", id);
    if (r < 0) return r;
    r = sd_bus_message_open_container(reply, 'a', "{sv}");
    if (r < 0) return r;

    if (is_sep) {
        r = sd_bus_message_append(reply, "{sv}", "type", "s", "separator");
        if (r < 0) return r;
    } else {
        r = sd_bus_message_append(reply, "{sv}", "label", "s", label ? label : "");
        if (r < 0) return r;
        if (!enabled) {
            r = sd_bus_message_append(reply, "{sv}", "enabled", "b", 0);
            if (r < 0) return r;
        }
    }
    r = sd_bus_message_close_container(reply); /* a{sv} */
    if (r < 0) return r;
    r = sd_bus_message_open_container(reply, 'a', "v");
    if (r < 0) return r;
    r = sd_bus_message_close_container(reply); /* av */
    if (r < 0) return r;
    r = sd_bus_message_close_container(reply); /* r */
    if (r < 0) return r;
    return sd_bus_message_close_container(reply); /* v */
}

static int menu_about_to_show(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    int32_t id = 0;
    sd_bus_message_read(m, "i", &id);
    return sd_bus_reply_method_return(m, "b", 0);
}

static int menu_get_layout(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    Tray *t = ud;
    int32_t parent_id = 0, depth = 0;
    sd_bus_message_read(m, "ii", &parent_id, &depth);
    sd_bus_message_skip(m, "as");

    sd_bus_message *reply = NULL;
    int r = sd_bus_message_new_method_return(m, &reply);
    if (r < 0) return r;

    r = sd_bus_message_append(reply, "u", t->menu_rev);
    if (r < 0) goto out;
    r = sd_bus_message_open_container(reply, 'r', "ia{sv}av");
    if (r < 0) goto out;
    r = sd_bus_message_append(reply, "i", (int32_t)0);
    if (r < 0) goto out;
    r = sd_bus_message_open_container(reply, 'a', "{sv}");
    if (r < 0) goto out;
    r = sd_bus_message_close_container(reply);
    if (r < 0) goto out;
    r = sd_bus_message_open_container(reply, 'a', "v");
    if (r < 0) goto out;

    append_menu_item(reply, 1, "Open wlplay", true, false);
    if (t->status_line[0]) {
        append_menu_item(reply, 2, "", true, true);
        append_menu_item(reply, 3, t->status_line, false, false);
    }
    if (t->recent_count > 0) {
        append_menu_item(reply, 4, "", true, true);
        for (int i = 0; i < t->recent_count; i++) {
            char lbl[120];
            snprintf(lbl, sizeof(lbl), "Play %s", t->recent[i].name);
            append_menu_item(reply, 10 + i, lbl, true, false);
        }
    }
    append_menu_item(reply, 19, "", true, true);
    append_menu_item(reply, 20, "Open Steam Store", true, false);
    if (t->steam_running) {
        append_menu_item(reply, 21, "Shutdown Steam", true, false);
    }
    append_menu_item(reply, 29, "", true, true);
    append_menu_item(reply, 30, "Quit", true, false);

    sd_bus_message_close_container(reply); /* av */
    sd_bus_message_close_container(reply); /* r */

    r = sd_bus_send(NULL, reply, NULL);
out:
    sd_bus_message_unref(reply);
    return r;
}

static int menu_event(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    Tray *t = ud;
    int32_t id = 0;
    const char *ev = NULL;
    uint32_t ts = 0;
    if (sd_bus_message_read(m, "is", &id, &ev) >= 0) {
        sd_bus_message_skip(m, "v");
        sd_bus_message_read(m, "u", &ts);
    }
    if (ev && strcmp(ev, "clicked") == 0) {
        if (id == 1) {
            if (t->cb.on_open) t->cb.on_open(t->ud);
            else tray_focus_or_spawn_ui();
        } else if (id >= 10 && id < 10 + t->recent_count) {
            uint32_t appid = t->recent[id - 10].appid;
            if (t->cb.on_launch_game) t->cb.on_launch_game(appid, t->ud);
        } else if (id == 20) {
            if (t->cb.on_open_store) t->cb.on_open_store(t->ud);
            else steam_uri_action(NULL, "steam://open/main", false);
        } else if (id == 21) {
            if (t->cb.on_shutdown_steam) t->cb.on_shutdown_steam(t->ud);
            else steam_shutdown();
        } else if (id == 30) {
            if (t->cb.on_quit) t->cb.on_quit(t->ud);
        }
    }
    return sd_bus_reply_method_return(m, "");
}

static int menu_prop_version(sd_bus *b, const char *p, const char *i, const char *prop,
                             sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)b; (void)p; (void)i; (void)prop; (void)ud; (void)err;
    return sd_bus_message_append(reply, "u", (uint32_t)3);
}

static int menu_prop_status(sd_bus *b, const char *p, const char *i, const char *prop,
                            sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)b; (void)p; (void)i; (void)prop; (void)ud; (void)err;
    return sd_bus_message_append(reply, "s", "normal");
}

static const sd_bus_vtable menu_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("AboutToShow", "i", "b", menu_about_to_show, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetLayout", "iias", "u(ia{sv}av)", menu_get_layout, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Event", "isvu", "", menu_event, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("Version", "u", menu_prop_version, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status", "s", menu_prop_status, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_SIGNAL("LayoutUpdated", "ui", 0),
    SD_BUS_VTABLE_END
};

static int register_reply_cb(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)m; (void)ud; (void)err;
    return 0;
}

static void register_with_watcher_async(Tray *t) {
    if (!t || !t->bus) return;
    sd_bus_call_method_async(
        t->bus, NULL,
        "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
        "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierItem",
        register_reply_cb, t, "s", "/StatusNotifierItem");
}

static int on_watcher_owner_changed(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    Tray *t = ud;
    const char *name = NULL, *old_o = NULL, *new_o = NULL;
    if (sd_bus_message_read(m, "sss", &name, &old_o, &new_o) >= 0) {
        if (name && strcmp(name, "org.kde.StatusNotifierWatcher") == 0 && new_o && *new_o) {
            register_with_watcher_async(t);
        }
    }
    return 0;
}

static int cmp_recent_games(const void *a, const void *b) {
    const Game *ga = *(const Game *const *)a;
    const Game *gb = *(const Game *const *)b;
    if (ga->last_played != gb->last_played) return ga->last_played > gb->last_played ? -1 : 1;
    return strcasecmp(ga->name, gb->name);
}

void tray_sync(Tray *t, const SteamState *st) {
    if (!t || !st) return;

    bool new_sr = st->steam_running;
    bool new_sig = (st->running_appid != 0 || st->active_downloads > 0);
    char new_status[128] = {0};

    if (st->running_appid != 0) {
        const Game *rg = NULL;
        for (size_t i = 0; i < st->game_count; i++) {
            if (st->games[i].appid == st->running_appid) { rg = &st->games[i]; break; }
        }
        snprintf(new_status, sizeof(new_status), "Playing: %.110s", rg ? rg->name : "Game");
    } else if (st->active_downloads > 0) {
        snprintf(new_status, sizeof(new_status), "Downloading (%d active)", st->active_downloads);
    } else if (st->steam_running) {
        snprintf(new_status, sizeof(new_status), "Steam running in background");
    }

    /* Gather top 5 recent installed games */
    const Game **inst = NULL;
    size_t icnt = 0;
    if (st->game_count > 0) {
        inst = malloc(st->game_count * sizeof(*inst));
        if (inst) {
            for (size_t i = 0; i < st->game_count; i++) {
                if (st->games[i].is_installed && !st->games[i].is_hidden)
                    inst[icnt++] = &st->games[i];
            }
            if (icnt > 1) qsort(inst, icnt, sizeof(*inst), cmp_recent_games);
        }
    }
    int rcnt = (int)(icnt < MAX_RECENT_MENU ? icnt : MAX_RECENT_MENU);
    bool menu_changed = (new_sr != t->steam_running || strcmp(new_status, t->status_line) != 0 ||
                         rcnt != t->recent_count);
    for (int i = 0; i < rcnt && !menu_changed; i++) {
        if (t->recent[i].appid != inst[i]->appid) menu_changed = true;
    }

    t->steam_running = new_sr;
    safe_copy(t->status_line, sizeof(t->status_line), new_status);
    t->recent_count = rcnt;
    for (int i = 0; i < rcnt; i++) {
        t->recent[i].appid = inst[i]->appid;
        safe_copy(t->recent[i].name, sizeof(t->recent[i].name), inst[i]->name);
    }
    free(inst);

    if (new_sig != t->active_signal) {
        t->active_signal = new_sig;
        render_tray_icon(t->icon_argb, t->active_signal);
        if (t->bus) sd_bus_emit_signal(t->bus, "/StatusNotifierItem", "org.kde.StatusNotifierItem", "NewIcon", "");
    }
    if (menu_changed && t->bus) {
        t->menu_rev++;
        sd_bus_emit_signal(t->bus, "/MenuBar", "com.canonical.dbusmenu", "LayoutUpdated", "ui", t->menu_rev, (int32_t)0);
    }
}

Tray *tray_create(const SteamState *st, const TrayCallbacks *cb, void *ud) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) rt = "/tmp";
    char lpath[PATH_MAX];
    snprintf(lpath, sizeof(lpath), "%s/wlplay-tray.lock", rt);
    int lfd = open(lpath, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lfd < 0) return NULL;
    if (flock(lfd, LOCK_EX | LOCK_NB) != 0) {
        close(lfd);
        return NULL;
    }

    Tray *t = calloc(1, sizeof(*t));
    if (!t) { close(lfd); return NULL; }
    t->lock_fd = lfd;
    if (cb) t->cb = *cb;
    t->ud = ud;
    t->menu_rev = 1;
    render_tray_icon(t->icon_argb, false);

    if (sd_bus_open_user(&t->bus) < 0) {
        tray_destroy(t);
        return NULL;
    }
    if (sd_bus_add_object_vtable(t->bus, &t->sni_slot, "/StatusNotifierItem",
                                 "org.kde.StatusNotifierItem", sni_vtable, t) < 0 ||
        sd_bus_add_object_vtable(t->bus, &t->menu_slot, "/MenuBar",
                                 "com.canonical.dbusmenu", menu_vtable, t) < 0) {
        tray_destroy(t);
        return NULL;
    }

    sd_bus_add_match(t->bus, &t->owner_slot,
                     "type='signal',sender='org.freedesktop.DBus',"
                     "interface='org.freedesktop.DBus',member='NameOwnerChanged',"
                     "arg0='org.kde.StatusNotifierWatcher'",
                     on_watcher_owner_changed, t);

    if (st) tray_sync(t, st);
    register_with_watcher_async(t);
    tray_process(t);
    return t;
}

void tray_destroy(Tray *t) {
    if (!t) return;
    if (t->owner_slot) sd_bus_slot_unref(t->owner_slot);
    if (t->menu_slot) sd_bus_slot_unref(t->menu_slot);
    if (t->sni_slot) sd_bus_slot_unref(t->sni_slot);
    if (t->bus) sd_bus_flush_close_unref(t->bus);
    if (t->lock_fd >= 0) close(t->lock_fd);
    free(t);
}

int tray_get_fd(const Tray *t) {
    return (t && t->bus) ? sd_bus_get_fd(t->bus) : -1;
}

void tray_process(Tray *t) {
    if (!t || !t->bus) return;
    while (sd_bus_process(t->bus, NULL) > 0) {}
    sd_bus_flush(t->bus);
}
