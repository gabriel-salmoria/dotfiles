#define _GNU_SOURCE
#include "tray.h"
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_SNI_ITEMS 24
#define MAX_MENU_NODES 128

typedef struct {
    int32_t id;
    int32_t parent_id;
    char label[128];
    bool is_separator;
    bool enabled;
    bool visible;
    bool has_submenu;
    bool expanded;
    int toggle_type;
    int toggle_state;
} MenuNode;

typedef struct {
    bool in_use;
    char key[256];      /* "<service><path>" */
    char service[160];  /* bus name (unique or well-known) */
    char owner[96];     /* unique owner ":1.xxx" for NameOwnerChanged cleanup */
    char path[160];     /* object path */
    char iface[64];     /* org.kde.StatusNotifierItem or org.freedesktop.StatusNotifierItem */
    char id[96];
    char status[32];    /* Passive | Active | NeedsAttention */
    char icon_name[128];
    char icon_theme_path[PATH_MAX];
    char menu_path[160];
    bool item_is_menu;

    cairo_surface_t *icon_surf;
    int icon_w;
    int icon_h;

    sd_bus_slot *sig_slot;
} SniItem;

struct TrayMon {
    sd_bus *bus; /* borrowed session sd-bus */
    sd_bus_slot *watcher_slot;
    sd_bus_slot *owner_slot;
    char host_name[96];

    SniItem items[MAX_SNI_ITEMS];
    bool dirty;

    /* Active DBusMenu tree cache while popup is open */
    int active_menu_item;
    MenuNode nodes[MAX_MENU_NODES];
    int node_count;
};

/* ---------- Pure Helpers ---------- */

void tray_strip_mnemonic(const char *src, char *dst, size_t dst_sz) {
    if (!dst || dst_sz == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t w = 0;
    for (size_t i = 0; src[i] && w + 1 < dst_sz; i++) {
        if (src[i] == '_') {
            if (src[i + 1] == '_') {
                dst[w++] = '_';
                i++;
            }
            continue;
        }
        dst[w++] = src[i];
    }
    dst[w] = '\0';
}

cairo_surface_t *tray_decode_argb_pixmap(const uint8_t *argb, int w, int h) {
    if (!argb || w <= 0 || h <= 0 || w > 512 || h > 512) return NULL;
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return NULL;
    }
    unsigned char *dst = cairo_image_surface_get_data(surf);
    int stride = cairo_image_surface_get_stride(surf);
    for (int y = 0; y < h; y++) {
        uint32_t *row = (uint32_t *)(dst + y * stride);
        const uint8_t *src = argb + (size_t)y * (size_t)w * 4U;
        for (int x = 0; x < w; x++) {
            uint32_t a = src[x * 4 + 0];
            uint32_t r = (src[x * 4 + 1] * a + 127U) / 255U;
            uint32_t g = (src[x * 4 + 2] * a + 127U) / 255U;
            uint32_t b = (src[x * 4 + 3] * a + 127U) / 255U;
            row[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    cairo_surface_mark_dirty(surf);
    return surf;
}

/* ---------- Icon File Lookup (SVG via librsvg, PNG via Cairo) ---------- */

static cairo_status_t png_read_fd(void *closure, unsigned char *data, unsigned int length) {
    int fd = *(int *)closure;
    unsigned int done = 0;
    while (done < length) {
        ssize_t n = read(fd, data + done, length - done);
        if (n <= 0) return CAIRO_STATUS_READ_ERROR;
        done += (unsigned int)n;
    }
    return CAIRO_STATUS_SUCCESS;
}

/* Rasterize SVG tray icons on demand via rsvg-convert so wlbar never links GLib/Pango/librsvg (~38 .so saved!) */
static cairo_surface_t *load_svg_ondemand(const char *path) {
    int pfd[2];
    if (pipe(pfd) != 0) return NULL;
    pid_t pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); return NULL; }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        execlp("rsvg-convert", "rsvg-convert", "-w", "32", "-h", "32", path, (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    cairo_surface_t *s = cairo_image_surface_create_from_png_stream(png_read_fd, &pfd[0]);
    close(pfd[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    if (!s || cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
        if (s) cairo_surface_destroy(s);
        return NULL;
    }
    return s;
}

static cairo_surface_t *load_icon_file(const char *path) {
    if (!path || !*path) return NULL;
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return NULL;

    size_t l = strlen(path);
    if (l >= 4 && strcasecmp(path + l - 4, ".png") == 0) {
        cairo_surface_t *s = cairo_image_surface_create_from_png(path);
        if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS) return s;
        cairo_surface_destroy(s);
        return NULL;
    }
    if (l >= 4 && strcasecmp(path + l - 4, ".svg") == 0) {
        return load_svg_ondemand(path);
    }
    return NULL;
}

static cairo_surface_t *try_icon_in_dir(const char *dir, const char *name) {
    if (!dir || !*dir || !name || !*name) return NULL;
    /* Prefer PNG first (zero-fork Cairo decode), fall back to SVG via on-demand rsvg-convert */
    static const char *exts[2] = { ".png", ".svg" };
    char cand[PATH_MAX];
    for (int e = 0; e < 2; e++) {
        snprintf(cand, sizeof(cand), "%.3800s/%.120s%s", dir, name, exts[e]);
        cairo_surface_t *s = load_icon_file(cand);
        if (s) return s;
    }
    static const char *subs[] = {
        "24x24/apps", "24x24/status", "24x24/panel",
        "22x22/apps", "22x22/status", "22x22/panel",
        "32x32/apps", "32x32/status", "48x48/apps",
        "scalable/apps", "scalable/status", "scalable/panel",
        "hicolor/24x24/apps", "hicolor/32x32/apps", "hicolor/48x48/apps", "hicolor/scalable/apps",
    };
    for (size_t i = 0; i < sizeof(subs) / sizeof(subs[0]); i++) {
        for (int e = 0; e < 2; e++) {
            snprintf(cand, sizeof(cand), "%.3600s/%s/%.120s%s", dir, subs[i], name, exts[e]);
            cairo_surface_t *s = load_icon_file(cand);
            if (s) return s;
        }
    }
    return NULL;
}

static cairo_surface_t *resolve_icon_name(const char *name, const char *theme_path) {
    if (!name || !*name) return NULL;
    if (name[0] == '/') return load_icon_file(name);

    cairo_surface_t *s = NULL;
    if (theme_path && theme_path[0]) {
        s = try_icon_in_dir(theme_path, name);
        if (s) return s;
    }

    const char *home = getenv("HOME");
    if (home) {
        char udir[PATH_MAX];
        snprintf(udir, sizeof(udir), "%.3800s/.local/share/icons/hicolor", home);
        if ((s = try_icon_in_dir(udir, name))) return s;
        snprintf(udir, sizeof(udir), "%.3800s/.local/share/icons", home);
        if ((s = try_icon_in_dir(udir, name))) return s;
    }

    static const char *sys_dirs[] = {
        "/usr/share/icons/Papirus-Dark",
        "/usr/share/icons/Papirus",
        "/usr/share/icons/hicolor",
        "/usr/share/pixmaps",
    };
    for (size_t i = 0; i < sizeof(sys_dirs) / sizeof(sys_dirs[0]); i++) {
        if ((s = try_icon_in_dir(sys_dirs[i], name))) return s;
    }
    return NULL;
}

/* ---------- SNI Item Property Fetching ---------- */

static void set_item_surface(SniItem *it, cairo_surface_t *surf) {
    if (it->icon_surf) cairo_surface_destroy(it->icon_surf);
    it->icon_surf = surf;
    if (surf) {
        it->icon_w = cairo_image_surface_get_width(surf);
        it->icon_h = cairo_image_surface_get_height(surf);
    } else {
        it->icon_w = 0;
        it->icon_h = 0;
    }
}

static void fetch_item_props(TrayMon *t, SniItem *it) {
    if (!t->bus || !it || !it->in_use) return;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *rep = NULL;
    const char *ifaces[2] = { "org.kde.StatusNotifierItem", "org.freedesktop.StatusNotifierItem" };
    int r = -1;
    for (int k = 0; k < 2; k++) {
        sd_bus_error_free(&err);
        r = sd_bus_call_method(t->bus, it->service, it->path,
                               "org.freedesktop.DBus.Properties", "GetAll",
                               &err, &rep, "s", ifaces[k]);
        if (r >= 0 && rep) {
            snprintf(it->iface, sizeof(it->iface), "%s", ifaces[k]);
            break;
        }
    }
    if (r < 0 || !rep) {
        sd_bus_error_free(&err);
        return;
    }

    cairo_surface_t *pixmap_surf = NULL;
    int best_score = 1000000;

    if (sd_bus_message_enter_container(rep, 'a', "{sv}") >= 0) {
        while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
            const char *k = NULL;
            sd_bus_message_read(rep, "s", &k);
            if (!k) { sd_bus_message_skip(rep, "v"); sd_bus_message_exit_container(rep); continue; }

            if (strcmp(k, "Id") == 0) {
                const char *v = NULL;
                if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                    if (sd_bus_message_read(rep, "s", &v) >= 0 && v) snprintf(it->id, sizeof(it->id), "%s", v);
                    sd_bus_message_exit_container(rep);
                }
            } else if (strcmp(k, "Status") == 0) {
                const char *v = NULL;
                if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                    if (sd_bus_message_read(rep, "s", &v) >= 0 && v) snprintf(it->status, sizeof(it->status), "%s", v);
                    sd_bus_message_exit_container(rep);
                }
            } else if (strcmp(k, "IconName") == 0) {
                const char *v = NULL;
                if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                    if (sd_bus_message_read(rep, "s", &v) >= 0 && v) snprintf(it->icon_name, sizeof(it->icon_name), "%s", v);
                    sd_bus_message_exit_container(rep);
                }
            } else if (strcmp(k, "IconThemePath") == 0) {
                const char *v = NULL;
                if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                    if (sd_bus_message_read(rep, "s", &v) >= 0 && v)
                        snprintf(it->icon_theme_path, sizeof(it->icon_theme_path), "%s", v);
                    sd_bus_message_exit_container(rep);
                }
            } else if (strcmp(k, "ItemIsMenu") == 0) {
                int v = 0;
                if (sd_bus_message_enter_container(rep, 'v', "b") >= 0) {
                    if (sd_bus_message_read(rep, "b", &v) >= 0) it->item_is_menu = (v != 0);
                    sd_bus_message_exit_container(rep);
                }
            } else if (strcmp(k, "Menu") == 0) {
                const char *v = NULL;
                if (sd_bus_message_enter_container(rep, 'v', "o") >= 0) {
                    if (sd_bus_message_read(rep, "o", &v) >= 0 && v) snprintf(it->menu_path, sizeof(it->menu_path), "%s", v);
                    sd_bus_message_exit_container(rep);
                }
            } else if (strcmp(k, "IconPixmap") == 0) {
                if (sd_bus_message_enter_container(rep, 'v', "a(iiay)") >= 0) {
                    if (sd_bus_message_enter_container(rep, 'a', "(iiay)") >= 0) {
                        while (sd_bus_message_enter_container(rep, 'r', "iiay") > 0) {
                            int32_t pw = 0, ph = 0;
                            const void *bytes = NULL;
                            size_t nbytes = 0;
                            if (sd_bus_message_read(rep, "ii", &pw, &ph) >= 0 &&
                                sd_bus_message_read_array(rep, 'y', &bytes, &nbytes) >= 0 &&
                                pw > 0 && ph > 0 && nbytes == (size_t)pw * (size_t)ph * 4U) {
                                /* Prefer smallest icon >= 22px (for crisp 15px @ 1.25x), else largest */
                                int target = 24;
                                int score = (pw >= target) ? (pw - target) : (1000 + (target - pw));
                                if (score < best_score) {
                                    cairo_surface_t *cand = tray_decode_argb_pixmap((const uint8_t *)bytes, pw, ph);
                                    if (cand) {
                                        if (pixmap_surf) cairo_surface_destroy(pixmap_surf);
                                        pixmap_surf = cand;
                                        best_score = score;
                                    }
                                }
                            }
                            sd_bus_message_exit_container(rep);
                        }
                        sd_bus_message_exit_container(rep);
                    }
                    sd_bus_message_exit_container(rep);
                }
            } else {
                sd_bus_message_skip(rep, "v");
            }
            sd_bus_message_exit_container(rep);
        }
        sd_bus_message_exit_container(rep);
    }

    sd_bus_message_unref(rep);
    sd_bus_error_free(&err);

    /* Prefer IconName if resolved cleanly, else IconPixmap (OBS/Steam often supply IconPixmap directly) */
    cairo_surface_t *named = resolve_icon_name(it->icon_name, it->icon_theme_path);
    if (named) {
        set_item_surface(it, named);
        if (pixmap_surf) cairo_surface_destroy(pixmap_surf);
    } else if (pixmap_surf) {
        set_item_surface(it, pixmap_surf);
    }
    t->dirty = true;
}

static int on_item_signal(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    TrayMon *t = ud;
    const char *sender = sd_bus_message_get_sender(m);
    const char *path = sd_bus_message_get_path(m);
    const char *member = sd_bus_message_get_member(m);
    if (!sender || !member) return 0;

    if (strcmp(member, "NewIcon") == 0 || strcmp(member, "NewAttentionIcon") == 0 ||
        strcmp(member, "NewStatus") == 0 || strcmp(member, "NewIconThemePath") == 0) {
        for (int i = 0; i < MAX_SNI_ITEMS; i++) {
            SniItem *it = &t->items[i];
            if (!it->in_use) continue;
            if ((strcmp(it->owner, sender) == 0 || strcmp(it->service, sender) == 0) &&
                (!path || strcmp(it->path, path) == 0)) {
                fetch_item_props(t, it);
            }
        }
    }
    return 0;
}

static void free_item(TrayMon *t, SniItem *it) {
    if (!it || !it->in_use) return;
    char key_copy[256];
    snprintf(key_copy, sizeof(key_copy), "%s", it->key);
    if (it->sig_slot) sd_bus_slot_unref(it->sig_slot);
    if (it->icon_surf) cairo_surface_destroy(it->icon_surf);
    memset(it, 0, sizeof(*it));
    if (t->bus) {
        sd_bus_emit_signal(t->bus, "/StatusNotifierWatcher",
                           "org.kde.StatusNotifierWatcher",
                           "StatusNotifierItemUnregistered", "s", key_copy);
    }
    t->dirty = true;
}

/* ---------- org.kde.StatusNotifierWatcher VTable ---------- */

static int w_register_item(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    TrayMon *t = ud;
    const char *arg = NULL;
    if (sd_bus_message_read(m, "s", &arg) < 0 || !arg || !*arg) {
        return sd_bus_reply_method_return(m, "");
    }

    const char *sender = sd_bus_message_get_sender(m);
    char svc[160] = {0}, path[160] = {0};
    if (arg[0] == '/') {
        snprintf(svc, sizeof(svc), "%s", sender ? sender : "");
        snprintf(path, sizeof(path), "%s", arg);
    } else {
        snprintf(svc, sizeof(svc), "%s", arg);
        snprintf(path, sizeof(path), "/StatusNotifierItem");
    }
    if (!svc[0]) return sd_bus_reply_method_return(m, "");

    char key[256];
    snprintf(key, sizeof(key), "%.120s%.120s", svc, path);

    SniItem *slot = NULL;
    for (int i = 0; i < MAX_SNI_ITEMS; i++) {
        if (t->items[i].in_use && strcmp(t->items[i].key, key) == 0) {
            slot = &t->items[i];
            break;
        }
        if (!t->items[i].in_use && !slot) slot = &t->items[i];
    }
    if (!slot) return sd_bus_reply_method_return(m, "");

    bool is_new = !slot->in_use;
    if (is_new) {
        memset(slot, 0, sizeof(*slot));
        slot->in_use = true;
        snprintf(slot->key, sizeof(slot->key), "%s", key);
        snprintf(slot->service, sizeof(slot->service), "%s", svc);
        snprintf(slot->owner, sizeof(slot->owner), "%.95s", sender ? sender : svc);
        snprintf(slot->path, sizeof(slot->path), "%s", path);
        snprintf(slot->status, sizeof(slot->status), "Active");

        /* Resolve unique owner if svc is a well-known name */
        if (svc[0] != ':') {
            sd_bus_message *orep = NULL;
            sd_bus_error oerr = SD_BUS_ERROR_NULL;
            if (sd_bus_call_method(t->bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                   "org.freedesktop.DBus", "GetNameOwner",
                                   &oerr, &orep, "s", svc) >= 0 && orep) {
                const char *ow = NULL;
                if (sd_bus_message_read(orep, "s", &ow) >= 0 && ow)
                    snprintf(slot->owner, sizeof(slot->owner), "%s", ow);
                sd_bus_message_unref(orep);
            }
            sd_bus_error_free(&oerr);
        }

        char match[320];
        snprintf(match, sizeof(match), "type='signal',sender='%s'", slot->owner);
        sd_bus_add_match(t->bus, &slot->sig_slot, match, on_item_signal, t);
    }

    fetch_item_props(t, slot);
    if (is_new) {
        sd_bus_emit_signal(t->bus, "/StatusNotifierWatcher",
                           "org.kde.StatusNotifierWatcher",
                           "StatusNotifierItemRegistered", "s", slot->key);
    }
    return sd_bus_reply_method_return(m, "");
}

static int w_register_host(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    TrayMon *t = ud;
    const char *host = NULL;
    sd_bus_message_read(m, "s", &host);
    sd_bus_emit_signal(t->bus, "/StatusNotifierWatcher",
                       "org.kde.StatusNotifierWatcher",
                       "StatusNotifierHostRegistered", "");
    return sd_bus_reply_method_return(m, "");
}

static int w_prop_items(sd_bus *bus, const char *path, const char *iface,
                        const char *prop, sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)bus; (void)path; (void)iface; (void)prop; (void)err;
    TrayMon *t = ud;
    int r = sd_bus_message_open_container(reply, 'a', "s");
    if (r < 0) return r;
    for (int i = 0; i < MAX_SNI_ITEMS; i++) {
        if (t->items[i].in_use) sd_bus_message_append(reply, "s", t->items[i].key);
    }
    return sd_bus_message_close_container(reply);
}

static int w_prop_host_reg(sd_bus *bus, const char *path, const char *iface,
                           const char *prop, sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)bus; (void)path; (void)iface; (void)prop; (void)ud; (void)err;
    return sd_bus_message_append(reply, "b", 1);
}

static int w_prop_proto_ver(sd_bus *bus, const char *path, const char *iface,
                            const char *prop, sd_bus_message *reply, void *ud, sd_bus_error *err) {
    (void)bus; (void)path; (void)iface; (void)prop; (void)ud; (void)err;
    return sd_bus_message_append(reply, "i", 0);
}

static const sd_bus_vtable watcher_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("RegisterStatusNotifierItem", "s", "", w_register_item, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RegisterStatusNotifierHost", "s", "", w_register_host, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("RegisteredStatusNotifierItems", "as", w_prop_items, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("IsStatusNotifierHostRegistered", "b", w_prop_host_reg, 0, 0),
    SD_BUS_PROPERTY("ProtocolVersion", "i", w_prop_proto_ver, 0, 0),
    SD_BUS_SIGNAL("StatusNotifierItemRegistered", "s", 0),
    SD_BUS_SIGNAL("StatusNotifierItemUnregistered", "s", 0),
    SD_BUS_SIGNAL("StatusNotifierHostRegistered", "", 0),
    SD_BUS_VTABLE_END
};

static int on_name_owner_changed(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    TrayMon *t = ud;
    const char *name = NULL, *old_o = NULL, *new_o = NULL;
    if (sd_bus_message_read(m, "sss", &name, &old_o, &new_o) < 0) return 0;
    if (!new_o || new_o[0] != '\0') return 0; /* only care when owner vanishes */
    for (int i = 0; i < MAX_SNI_ITEMS; i++) {
        SniItem *it = &t->items[i];
        if (!it->in_use) continue;
        if ((name && strcmp(it->service, name) == 0) ||
            (name && strcmp(it->owner, name) == 0) ||
            (old_o && old_o[0] && strcmp(it->owner, old_o) == 0)) {
            free_item(t, it);
        }
    }
    return 0;
}

/* ---------- com.canonical.dbusmenu Client (Steam / OBS Native Menus) ---------- */

static void parse_dbusmenu_node(TrayMon *t, sd_bus_message *m, int32_t parent_id, bool is_root) {
    int32_t id = 0;
    if (sd_bus_message_read(m, "i", &id) < 0) return;

    MenuNode nd;
    memset(&nd, 0, sizeof(nd));
    nd.id = id;
    nd.parent_id = parent_id;
    nd.enabled = true;
    nd.visible = true;

    if (sd_bus_message_enter_container(m, 'a', "{sv}") >= 0) {
        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
            const char *k = NULL;
            sd_bus_message_read(m, "s", &k);
            if (!k) { sd_bus_message_skip(m, "v"); sd_bus_message_exit_container(m); continue; }

            if (strcmp(k, "label") == 0) {
                const char *v = NULL;
                if (sd_bus_message_enter_container(m, 'v', "s") >= 0) {
                    if (sd_bus_message_read(m, "s", &v) >= 0 && v)
                        tray_strip_mnemonic(v, nd.label, sizeof(nd.label));
                    sd_bus_message_exit_container(m);
                }
            } else if (strcmp(k, "type") == 0) {
                const char *v = NULL;
                if (sd_bus_message_enter_container(m, 'v', "s") >= 0) {
                    if (sd_bus_message_read(m, "s", &v) >= 0 && v && strcmp(v, "separator") == 0)
                        nd.is_separator = true;
                    sd_bus_message_exit_container(m);
                }
            } else if (strcmp(k, "enabled") == 0) {
                int v = 1;
                if (sd_bus_message_enter_container(m, 'v', "b") >= 0) {
                    if (sd_bus_message_read(m, "b", &v) >= 0) nd.enabled = (v != 0);
                    sd_bus_message_exit_container(m);
                }
            } else if (strcmp(k, "visible") == 0) {
                int v = 1;
                if (sd_bus_message_enter_container(m, 'v', "b") >= 0) {
                    if (sd_bus_message_read(m, "b", &v) >= 0) nd.visible = (v != 0);
                    sd_bus_message_exit_container(m);
                }
            } else if (strcmp(k, "children-display") == 0) {
                const char *v = NULL;
                if (sd_bus_message_enter_container(m, 'v', "s") >= 0) {
                    if (sd_bus_message_read(m, "s", &v) >= 0 && v && strcmp(v, "submenu") == 0)
                        nd.has_submenu = true;
                    sd_bus_message_exit_container(m);
                }
            } else if (strcmp(k, "toggle-type") == 0) {
                const char *v = NULL;
                if (sd_bus_message_enter_container(m, 'v', "s") >= 0) {
                    if (sd_bus_message_read(m, "s", &v) >= 0 && v) {
                        if (strcmp(v, "checkmark") == 0) nd.toggle_type = 1;
                        else if (strcmp(v, "radio") == 0) nd.toggle_type = 2;
                    }
                    sd_bus_message_exit_container(m);
                }
            } else if (strcmp(k, "toggle-state") == 0) {
                int32_t v = 0;
                if (sd_bus_message_enter_container(m, 'v', "i") >= 0) {
                    if (sd_bus_message_read(m, "i", &v) >= 0) nd.toggle_state = (v == 1) ? 1 : 0;
                    sd_bus_message_exit_container(m);
                }
            } else {
                sd_bus_message_skip(m, "v");
            }
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
    }

    int my_idx = -1;
    if (!is_root && nd.visible && (nd.is_separator || nd.label[0]) && t->node_count < MAX_MENU_NODES) {
        my_idx = t->node_count++;
        t->nodes[my_idx] = nd;
    }

    int child_cnt = 0;
    if (sd_bus_message_enter_container(m, 'a', "v") >= 0) {
        while (sd_bus_message_enter_container(m, 'v', "(ia{sv}av)") > 0) {
            if (sd_bus_message_enter_container(m, 'r', "ia{sv}av") >= 0) {
                child_cnt++;
                parse_dbusmenu_node(t, m, id, false);
                sd_bus_message_exit_container(m);
            }
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
    }
    if (my_idx >= 0 && child_cnt > 0) t->nodes[my_idx].has_submenu = true;
}

static void build_menu_view_rec(const TrayMon *t, int32_t parent_id, int depth, MenuView *mv) {
    for (int i = 0; i < t->node_count && mv->count < MAX_MENU_ITEMS; i++) {
        const MenuNode *nd = &t->nodes[i];
        if (nd->parent_id != parent_id || !nd->visible) continue;
        /* Avoid leading or duplicate separators */
        if (nd->is_separator && (mv->count == 0 || mv->rows[mv->count - 1].is_separator)) continue;
        MenuRow *row = &mv->rows[mv->count++];
        row->id = nd->id;
        row->depth = depth;
        snprintf(row->label, sizeof(row->label), "%s", nd->label);
        row->is_separator = nd->is_separator;
        row->enabled = nd->enabled;
        row->has_submenu = nd->has_submenu;
        row->toggle_type = nd->toggle_type;
        row->toggle_state = nd->toggle_state;
        if (nd->has_submenu && nd->expanded && depth < 3) {
            build_menu_view_rec(t, nd->id, depth + 1, mv);
        }
    }
    while (mv->count > 0 && mv->rows[mv->count - 1].is_separator) mv->count--;
}

static bool fetch_dbusmenu(TrayMon *t, int item_idx, MenuView *out_menu) {
    if (!t->bus || item_idx < 0 || item_idx >= MAX_SNI_ITEMS) return false;
    SniItem *it = &t->items[item_idx];
    if (!it->in_use || !it->menu_path[0]) return false;

    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *rep = NULL;
    /* Notify app so Steam/OBS refresh dynamic items before GetLayout */
    sd_bus_call_method(t->bus, it->service, it->menu_path,
                       "com.canonical.dbusmenu", "AboutToShow",
                       &err, &rep, "i", (int32_t)0);
    sd_bus_message_unref(rep);
    sd_bus_error_free(&err);
    rep = NULL;

    sd_bus_message *call = NULL;
    if (sd_bus_message_new_method_call(t->bus, &call, it->service, it->menu_path,
                                       "com.canonical.dbusmenu", "GetLayout") < 0) return false;
    sd_bus_message_append(call, "ii", (int32_t)0, (int32_t)-1);
    sd_bus_message_open_container(call, 'a', "s");
    sd_bus_message_close_container(call);

    int r = sd_bus_call(t->bus, call, 500000, &err, &rep);
    sd_bus_message_unref(call);
    if (r < 0 || !rep) {
        sd_bus_error_free(&err);
        return false;
    }

    t->node_count = 0;
    t->active_menu_item = item_idx;

    uint32_t rev = 0;
    if (sd_bus_message_read(rep, "u", &rev) >= 0 &&
        sd_bus_message_enter_container(rep, 'r', "ia{sv}av") >= 0) {
        parse_dbusmenu_node(t, rep, -1, true);
        sd_bus_message_exit_container(rep);
    }
    sd_bus_message_unref(rep);
    sd_bus_error_free(&err);

    memset(out_menu, 0, sizeof(*out_menu));
    out_menu->hover_idx = -1;
    build_menu_view_rec(t, 0, 0, out_menu);
    return out_menu->count > 0;
}

/* ---------- Public API ---------- */

TrayMon *tray_create(sd_bus *sess_bus) {
    TrayMon *t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->bus = sess_bus;
    t->active_menu_item = -1;
    if (!sess_bus) return t;

    sd_bus_add_object_vtable(sess_bus, &t->watcher_slot,
                             "/StatusNotifierWatcher",
                             "org.kde.StatusNotifierWatcher",
                             watcher_vtable, t);
    sd_bus_request_name(sess_bus, "org.kde.StatusNotifierWatcher",
                        SD_BUS_NAME_REPLACE_EXISTING | SD_BUS_NAME_ALLOW_REPLACEMENT);

    snprintf(t->host_name, sizeof(t->host_name), "org.kde.StatusNotifierHost-%d", (int)getpid());
    sd_bus_request_name(sess_bus, t->host_name, 0);

    sd_bus_add_match(sess_bus, &t->owner_slot,
                     "type='signal',sender='org.freedesktop.DBus',"
                     "interface='org.freedesktop.DBus',member='NameOwnerChanged'",
                     on_name_owner_changed, t);

    sd_bus_emit_signal(sess_bus, "/StatusNotifierWatcher",
                       "org.kde.StatusNotifierWatcher",
                       "StatusNotifierHostRegistered", "");
    return t;
}

void tray_destroy(TrayMon *t) {
    if (!t) return;
    for (int i = 0; i < MAX_SNI_ITEMS; i++) {
        if (t->items[i].in_use) {
            if (t->items[i].sig_slot) sd_bus_slot_unref(t->items[i].sig_slot);
            if (t->items[i].icon_surf) cairo_surface_destroy(t->items[i].icon_surf);
        }
    }
    if (t->owner_slot) sd_bus_slot_unref(t->owner_slot);
    if (t->watcher_slot) sd_bus_slot_unref(t->watcher_slot);
    if (t->bus) {
        sd_bus_release_name(t->bus, "org.kde.StatusNotifierWatcher");
        if (t->host_name[0]) sd_bus_release_name(t->bus, t->host_name);
    }
    free(t);
}

bool tray_consume_dirty(TrayMon *t) {
    if (!t) return false;
    bool d = t->dirty;
    t->dirty = false;
    return d;
}

void tray_fill_snap(const TrayMon *t, BarSnap *snap) {
    if (!t || !snap) return;
    snap->tray_count = 0;
    for (int i = 0; i < MAX_SNI_ITEMS && snap->tray_count < MAX_TRAY_ICONS; i++) {
        const SniItem *it = &t->items[i];
        if (!it->in_use) continue;
        if (strcasecmp(it->status, "Passive") == 0) continue;
        TrayIconSnap *ts = &snap->tray[snap->tray_count++];
        ts->tray_idx = i;
        ts->surface = it->icon_surf;
        ts->icon_w = it->icon_w;
        ts->icon_h = it->icon_h;
    }
}

bool tray_click_item(TrayMon *t, int tray_idx, int button, int sx, int sy,
                     MenuView *out_menu, int *out_item_idx) {
    if (!t || !t->bus || tray_idx < 0 || tray_idx >= MAX_SNI_ITEMS) return false;
    SniItem *it = &t->items[tray_idx];
    if (!it->in_use) return false;

    const char *iface = it->iface[0] ? it->iface : "org.kde.StatusNotifierItem";

    /* Right-click (or left-click when ItemIsMenu is true, e.g. Steam/AppIndicator) */
    if ((button == 2 || (button == 0 && it->item_is_menu)) && it->menu_path[0] && out_menu) {
        if (fetch_dbusmenu(t, tray_idx, out_menu)) {
            if (out_item_idx) *out_item_idx = tray_idx;
            return true;
        }
    }

    const char *method = (button == 1) ? "SecondaryActivate"
                       : (button == 2 ? "ContextMenu" : "Activate");
    sd_bus_call_method_async(t->bus, NULL, it->service, it->path, iface, method,
                             NULL, NULL, "ii", (int32_t)sx, (int32_t)sy);
    return false;
}

int tray_activate_menu_row(TrayMon *t, int tray_idx, int row_idx, MenuView *inout_menu) {
    if (!t || !t->bus || !inout_menu || row_idx < 0 || row_idx >= inout_menu->count) return 1;
    if (tray_idx < 0 || tray_idx >= MAX_SNI_ITEMS || !t->items[tray_idx].in_use) return 1;
    SniItem *it = &t->items[tray_idx];
    MenuRow *row = &inout_menu->rows[row_idx];
    if (row->is_separator || !row->enabled) return 0;

    if (row->has_submenu) {
        /* Toggle inline expansion and notify AboutToShow for lazy submenus */
        for (int i = 0; i < t->node_count; i++) {
            if (t->nodes[i].id == row->id) {
                t->nodes[i].expanded = !t->nodes[i].expanded;
                if (t->nodes[i].expanded && it->menu_path[0]) {
                    sd_bus_error err = SD_BUS_ERROR_NULL;
                    sd_bus_message *rep = NULL;
                    sd_bus_call_method(t->bus, it->service, it->menu_path,
                                       "com.canonical.dbusmenu", "AboutToShow",
                                       &err, &rep, "i", row->id);
                    sd_bus_message_unref(rep);
                    sd_bus_error_free(&err);
                }
                break;
            }
        }
        int prev_hov = row_idx;
        memset(inout_menu, 0, sizeof(*inout_menu));
        build_menu_view_rec(t, 0, 0, inout_menu);
        inout_menu->hover_idx = (prev_hov < inout_menu->count) ? prev_hov : -1;
        return 0;
    }

    if (it->menu_path[0]) {
        sd_bus_message *call = NULL;
        if (sd_bus_message_new_method_call(t->bus, &call, it->service, it->menu_path,
                                           "com.canonical.dbusmenu", "Event") >= 0) {
            sd_bus_message_append(call, "is", row->id, "clicked");
            sd_bus_message_open_container(call, 'v', "i");
            sd_bus_message_append(call, "i", (int32_t)0);
            sd_bus_message_close_container(call);
            sd_bus_message_append(call, "u", (uint32_t)time(NULL));
            sd_bus_send(t->bus, call, NULL);
            sd_bus_message_unref(call);
        }
    }
    return 1;
}
