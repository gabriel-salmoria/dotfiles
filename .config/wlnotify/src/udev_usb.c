#define _GNU_SOURCE
#include "udev_usb.h"

#include <ctype.h>
#include <fcntl.h>
#include <libudev.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_KNOWN_USB 16

typedef struct {
    char dev[64];
    char label[96];
} KnownUsb;

struct WlnUsb {
    struct udev *udev;
    struct udev_monitor *mon;
    int fd;
    KnownUsb known[MAX_KNOWN_USB];
    int nknown;
    WlnUsbNotifyCb cb;
    void *ud;
};

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Decode udev *_ENC strings (\x20 -> ' ') and replace underscores from ID_MODEL */
static void decode_udev_label(const char *src, char *dst, size_t dsz, bool replace_us) {
    size_t out = 0;
    if (!src || dsz == 0) { if (dsz) dst[0] = '\0'; return; }
    for (const char *p = src; *p && out + 1 < dsz; ) {
        if (p[0] == '\\' && p[1] == 'x' && p[2] && p[3]) {
            int hi = hex_val(p[2]), lo = hex_val(p[3]);
            if (hi >= 0 && lo >= 0) {
                char ch = (char)((hi << 4) | lo);
                if ((unsigned char)ch >= 0x20) dst[out++] = ch;
                p += 4;
                continue;
            }
        }
        char ch = *p++;
        if (replace_us && ch == '_') ch = ' ';
        dst[out++] = ch;
    }
    while (out > 0 && dst[out - 1] == ' ') out--;
    dst[out] = '\0';
}

static void extract_label(struct udev_device *dev, const char *devname, char *out, size_t osz) {
    const char *enc = udev_device_get_property_value(dev, "ID_FS_LABEL_ENC");
    if (enc && enc[0]) {
        decode_udev_label(enc, out, osz, false);
        if (out[0]) return;
    }
    const char *lbl = udev_device_get_property_value(dev, "ID_FS_LABEL");
    if (lbl && lbl[0]) {
        snprintf(out, osz, "%s", lbl);
        return;
    }
    const char *model = udev_device_get_property_value(dev, "ID_MODEL_ENC");
    if (model && model[0]) {
        decode_udev_label(model, out, osz, true);
        if (out[0]) return;
    }
    model = udev_device_get_property_value(dev, "ID_MODEL");
    if (model && model[0]) {
        decode_udev_label(model, out, osz, true);
        if (out[0]) return;
    }
    snprintf(out, osz, "%s", devname);
}

static void format_dev_size(const char *devname, char *out, size_t osz) {
    out[0] = '\0';
    char p[160];
    snprintf(p, sizeof(p), "/sys/class/block/%.63s/size", devname);
    FILE *f = fopen(p, "r");
    if (!f) return;
    unsigned long long sectors = 0;
    if (fscanf(f, "%llu", &sectors) != 1 || sectors == 0) {
        fclose(f);
        return;
    }
    fclose(f);
    double bytes = (double)sectors * 512.0;
    if (bytes >= 1e12)      snprintf(out, osz, "%.1f TB", bytes / 1e12);
    else if (bytes >= 1e9)  snprintf(out, osz, "%.0f GB", bytes / 1e9);
    else if (bytes >= 1e6)  snprintf(out, osz, "%.0f MB", bytes / 1e6);
    else                    snprintf(out, osz, "%.0f KB", bytes / 1e3);
}

static bool is_usb_filesystem(struct udev_device *dev) {
    const char *bus = udev_device_get_property_value(dev, "ID_BUS");
    const char *usage = udev_device_get_property_value(dev, "ID_FS_USAGE");
    if (!bus || strcmp(bus, "usb") != 0) return false;
    if (!usage || strcmp(usage, "filesystem") != 0) return false;
    const char *sysname = udev_device_get_sysname(dev);
    if (!sysname || !sysname[0]) return false;
    /* Ignore loop, dm-, zram */
    if (strncmp(sysname, "loop", 4) == 0 || strncmp(sysname, "dm-", 3) == 0 ||
        strncmp(sysname, "zram", 4) == 0) return false;
    return true;
}

static void known_add(WlnUsb *u, const char *dev, const char *label) {
    for (int i = 0; i < u->nknown; i++) {
        if (strcmp(u->known[i].dev, dev) == 0) {
            snprintf(u->known[i].label, sizeof(u->known[i].label), "%.95s", label);
            return;
        }
    }
    if (u->nknown >= MAX_KNOWN_USB) {
        memmove(&u->known[0], &u->known[1], (size_t)(MAX_KNOWN_USB - 1) * sizeof(KnownUsb));
        u->nknown = MAX_KNOWN_USB - 1;
    }
    snprintf(u->known[u->nknown].dev, sizeof(u->known[0].dev), "%.63s", dev);
    snprintf(u->known[u->nknown].label, sizeof(u->known[0].label), "%.95s", label);
    u->nknown++;
}

static bool known_pop(WlnUsb *u, const char *dev, char *label_out, size_t lsz) {
    for (int i = 0; i < u->nknown; i++) {
        if (strcmp(u->known[i].dev, dev) == 0) {
            snprintf(label_out, lsz, "%s", u->known[i].label);
            if (i < u->nknown - 1) {
                memmove(&u->known[i], &u->known[i + 1],
                        (size_t)(u->nknown - 1 - i) * sizeof(KnownUsb));
            }
            u->nknown--;
            return true;
        }
    }
    return false;
}

static void seed_existing_usb(WlnUsb *u) {
    struct udev_enumerate *en = udev_enumerate_new(u->udev);
    if (!en) return;
    udev_enumerate_add_match_subsystem(en, "block");
    udev_enumerate_add_match_property(en, "ID_BUS", "usb");
    udev_enumerate_add_match_property(en, "ID_FS_USAGE", "filesystem");
    udev_enumerate_scan_devices(en);

    struct udev_list_entry *entry = NULL;
    udev_list_entry_foreach(entry, udev_enumerate_get_list_entry(en)) {
        const char *syspath = udev_list_entry_get_name(entry);
        struct udev_device *dev = udev_device_new_from_syspath(u->udev, syspath);
        if (!dev) continue;
        if (is_usb_filesystem(dev)) {
            const char *sysname = udev_device_get_sysname(dev);
            char label[96];
            extract_label(dev, sysname, label, sizeof(label));
            known_add(u, sysname, label);
        }
        udev_device_unref(dev);
    }
    udev_enumerate_unref(en);
}

WlnUsb *wln_usb_create(WlnUsbNotifyCb cb, void *ud) {
    WlnUsb *u = calloc(1, sizeof(*u));
    if (!u) return NULL;
    u->fd = -1;
    u->cb = cb;
    u->ud = ud;

    u->udev = udev_new();
    if (!u->udev) { free(u); return NULL; }

    seed_existing_usb(u);

    u->mon = udev_monitor_new_from_netlink(u->udev, "udev");
    if (!u->mon) {
        wln_usb_destroy(u);
        return NULL;
    }
    udev_monitor_filter_add_match_subsystem_devtype(u->mon, "block", NULL);
    if (udev_monitor_enable_receiving(u->mon) < 0) {
        wln_usb_destroy(u);
        return NULL;
    }
    u->fd = udev_monitor_get_fd(u->mon);
    int fl = fcntl(u->fd, F_GETFL, 0);
    if (fl >= 0) fcntl(u->fd, F_SETFL, fl | O_NONBLOCK);
    int fdfl = fcntl(u->fd, F_GETFD, 0);
    if (fdfl >= 0) fcntl(u->fd, F_SETFD, fdfl | FD_CLOEXEC);
    return u;
}

void wln_usb_destroy(WlnUsb *u) {
    if (!u) return;
    if (u->mon)  udev_monitor_unref(u->mon);
    if (u->udev) udev_unref(u->udev);
    free(u);
}

int wln_usb_get_fd(WlnUsb *u) {
    return u ? u->fd : -1;
}

void wln_usb_dispatch(WlnUsb *u) {
    if (!u || !u->mon) return;
    struct udev_device *dev;
    while ((dev = udev_monitor_receive_device(u->mon)) != NULL) {
        const char *action = udev_device_get_action(dev);
        const char *sysname = udev_device_get_sysname(dev);
        if (action && sysname && sysname[0] && u->cb) {
            if (strcmp(action, "add") == 0 && is_usb_filesystem(dev)) {
                char label[96], sz[32], body[192], tag[80];
                extract_label(dev, sysname, label, sizeof(label));
                format_dev_size(sysname, sz, sizeof(sz));
                known_add(u, sysname, label);

                if (sz[0]) snprintf(body, sizeof(body), "%s (%s) connected", label, sz);
                else       snprintf(body, sizeof(body), "%s connected", label);
                snprintf(tag, sizeof(tag), "usb-%.63s", sysname);

                WlnIncoming in;
                memset(&in, 0, sizeof(in));
                in.app_name = "USB Drive";
                in.summary = "USB Drive";
                in.body = body;
                in.icon_name = "drive-removable-media-usb";
                in.sync_tag = tag;
                in.usb_dev = sysname;
                in.urgency = WLN_URG_NORMAL;
                in.timeout_ms = 6000;
                in.progress = -1;
                in.has_default_action = true;
                snprintf(in.actions[0].key, sizeof(in.actions[0].key), "open");
                snprintf(in.actions[0].label, sizeof(in.actions[0].label), "Open");
                in.nactions = 1;
                u->cb(u->ud, &in);
            } else if (strcmp(action, "remove") == 0) {
                char label[96];
                if (known_pop(u, sysname, label, sizeof(label))) {
                    char body[192], tag[80];
                    snprintf(body, sizeof(body), "%s removed", label);
                    snprintf(tag, sizeof(tag), "usb-%.63s", sysname);

                    WlnIncoming in;
                    memset(&in, 0, sizeof(in));
                    in.app_name = "USB Drive";
                    in.summary = "USB Drive";
                    in.body = body;
                    in.icon_name = "drive-removable-media-usb";
                    in.sync_tag = tag;
                    in.urgency = WLN_URG_LOW;
                    in.timeout_ms = 2500;
                    in.progress = -1;
                    u->cb(u->ud, &in);
                }
            }
        }
        udev_device_unref(dev);
    }
}

static bool valid_devname(const char *s) {
    if (!s || !s[0] || strlen(s) >= 48) return false;
    for (const char *p = s; *p; p++) {
        if (!isalnum((unsigned char)*p) && *p != '_' && *p != '-') return false;
    }
    return true;
}

void wln_usb_open(const char *devname) {
    if (!valid_devname(devname)) return;
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid > 0) {
        waitpid(pid, NULL, 0);
        return;
    }
    /* Grandchild so init reaps it (zero zombies) */
    if (fork() != 0) _exit(0);
    setsid();

    char devpath[96];
    snprintf(devpath, sizeof(devpath), "/dev/%s", devname);

    /* Query existing mountpoint via findmnt, else mount via udisksctl and re-query */
    const char *script =
        "dev=\"$1\"; "
        "mp=$(findmnt -n -o TARGET --source \"$dev\" 2>/dev/null | head -n1); "
        "if [ -z \"$mp\" ]; then "
        "  udisksctl mount --no-user-interaction -b \"$dev\" >/dev/null 2>&1 || exit 1; "
        "  mp=$(findmnt -n -o TARGET --source \"$dev\" 2>/dev/null | head -n1); "
        "fi; "
        "[ -n \"$mp\" ] && exec /home/gabs/.local/bin/wlfm \"$mp\"";
    execl("/bin/sh", "sh", "-c", script, "sh", devpath, (char *)NULL);
    _exit(127);
}
