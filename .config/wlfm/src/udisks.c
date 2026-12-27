#define _GNU_SOURCE
#include "udisks.h"
#include "fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <systemd/sd-bus.h>

#define UDISKS_SVC "org.freedesktop.UDisks2"
#define UDISKS_ROOT "/org/freedesktop/UDisks2"

typedef struct {
    char obj_path[256];
    char vendor[64];
    char model[128];
    bool removable;
    bool can_power_off;
} DriveInfo;

struct UdisksClient {
    sd_bus *bus;
    sd_bus_slot *slot_add;
    sd_bus_slot *slot_rem;
    sd_bus_slot *slot_prop;

    UdisksChangedCb on_change;
    void *on_change_ud;

    UdisksDev devs[MAX_UDISKS_DEVS];
    int count;
};

static bool read_byte_string(sd_bus_message *m, char *out, size_t out_sz) {
    const void *ptr = NULL;
    size_t len = 0;
    if (sd_bus_message_read_array(m, 'y', &ptr, &len) <= 0) return false;
    if (len == 0) { out[0] = '\0'; return true; }
    size_t cp = len;
    while (cp > 0 && ((const char *)ptr)[cp - 1] == '\0') cp--;
    if (cp >= out_sz) cp = out_sz - 1;
    memcpy(out, ptr, cp);
    out[cp] = '\0';
    return true;
}

static bool parse_props_dict(sd_bus_message *m, const char *iface,
                             UdisksDev *blk, bool *has_fs, bool *has_enc,
                             DriveInfo *drv, bool *has_drv) {
    if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0) return false;
    while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
        const char *key = NULL;
        if (sd_bus_message_read(m, "s", &key) < 0) break;

        if (strcmp(iface, "org.freedesktop.UDisks2.Block") == 0 && blk) {
            if (strcmp(key, "Device") == 0) {
                if (sd_bus_message_enter_container(m, 'v', "ay") > 0) {
                    read_byte_string(m, blk->device_node, sizeof(blk->device_node));
                    sd_bus_message_exit_container(m);
                } else sd_bus_message_skip(m, "v");
            } else if (strcmp(key, "IdLabel") == 0) {
                const char *s = NULL;
                if (sd_bus_message_read(m, "v", "s", &s) >= 0 && s)
                    snprintf(blk->label, sizeof(blk->label), "%s", s);
                else sd_bus_message_skip(m, "v");
            } else if (strcmp(key, "IdType") == 0) {
                const char *s = NULL;
                if (sd_bus_message_read(m, "v", "s", &s) >= 0 && s)
                    snprintf(blk->fstype, sizeof(blk->fstype), "%s", s);
                else sd_bus_message_skip(m, "v");
            } else if (strcmp(key, "Drive") == 0) {
                const char *o = NULL;
                if (sd_bus_message_read(m, "v", "o", &o) >= 0 && o)
                    snprintf(blk->drive_path, sizeof(blk->drive_path), "%s", o);
                else sd_bus_message_skip(m, "v");
            } else if (strcmp(key, "CryptoBackingDevice") == 0) {
                const char *o = NULL;
                if (sd_bus_message_read(m, "v", "o", &o) >= 0 && o && strcmp(o, "/") != 0)
                    snprintf(blk->crypto_backing, sizeof(blk->crypto_backing), "%s", o);
                else sd_bus_message_skip(m, "v");
            } else if (strcmp(key, "Size") == 0) {
                uint64_t sz = 0;
                if (sd_bus_message_read(m, "v", "t", &sz) >= 0) blk->size = sz;
                else sd_bus_message_skip(m, "v");
            } else if (strcmp(key, "HintSystem") == 0) {
                int b = 0;
                if (sd_bus_message_read(m, "v", "b", &b) >= 0) blk->is_system = (b != 0);
                else sd_bus_message_skip(m, "v");
            } else if (strcmp(key, "HintIgnore") == 0) {
                int b = 0;
                if (sd_bus_message_read(m, "v", "b", &b) >= 0) blk->hint_ignore = (b != 0);
                else sd_bus_message_skip(m, "v");
            } else {
                sd_bus_message_skip(m, "v");
            }
        } else if (strcmp(iface, "org.freedesktop.UDisks2.Filesystem") == 0 && blk) {
            if (has_fs) *has_fs = true;
            if (strcmp(key, "MountPoints") == 0) {
                if (sd_bus_message_enter_container(m, 'v', "aay") > 0) {
                    if (sd_bus_message_enter_container(m, 'a', "ay") > 0) {
                        char mp[PATH_MAX];
                        while (read_byte_string(m, mp, sizeof(mp))) {
                            if (mp[0] && !blk->mount_point[0]) {
                                snprintf(blk->mount_point, sizeof(blk->mount_point), "%s", mp);
                                blk->is_mounted = true;
                            }
                        }
                        sd_bus_message_exit_container(m);
                    }
                    sd_bus_message_exit_container(m);
                } else sd_bus_message_skip(m, "v");
            } else {
                sd_bus_message_skip(m, "v");
            }
        } else if (strcmp(iface, "org.freedesktop.UDisks2.Encrypted") == 0 && blk) {
            if (has_enc) *has_enc = true;
            blk->is_encrypted = true;
            if (strcmp(key, "CleartextDevice") == 0) {
                const char *o = NULL;
                if (sd_bus_message_read(m, "v", "o", &o) >= 0 && o && strcmp(o, "/") != 0)
                    blk->is_unlocked = true;
                else sd_bus_message_skip(m, "v");
            } else {
                sd_bus_message_skip(m, "v");
            }
        } else if (strcmp(iface, "org.freedesktop.UDisks2.Drive") == 0 && drv) {
            if (has_drv) *has_drv = true;
            if (strcmp(key, "Removable") == 0 || strcmp(key, "MediaRemovable") == 0) {
                int b = 0;
                if (sd_bus_message_read(m, "v", "b", &b) >= 0 && b) drv->removable = true;
                else sd_bus_message_skip(m, "v");
            } else if (strcmp(key, "CanPowerOff") == 0) {
                int b = 0;
                if (sd_bus_message_read(m, "v", "b", &b) >= 0) drv->can_power_off = (b != 0);
                else sd_bus_message_skip(m, "v");
            } else if (strcmp(key, "Vendor") == 0) {
                const char *s = NULL;
                if (sd_bus_message_read(m, "v", "s", &s) >= 0 && s)
                    snprintf(drv->vendor, sizeof(drv->vendor), "%s", s);
                else sd_bus_message_skip(m, "v");
            } else if (strcmp(key, "Model") == 0) {
                const char *s = NULL;
                if (sd_bus_message_read(m, "v", "s", &s) >= 0 && s)
                    snprintf(drv->model, sizeof(drv->model), "%s", s);
                else sd_bus_message_skip(m, "v");
            } else {
                sd_bus_message_skip(m, "v");
            }
        } else {
            sd_bus_message_skip(m, "v");
        }
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    return true;
}

static void udisks_refresh_sync(UdisksClient *uc) {
    if (!uc || !uc->bus) return;
    sd_bus_message *reply = NULL;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int r = sd_bus_call_method(uc->bus, UDISKS_SVC, UDISKS_ROOT,
                               "org.freedesktop.DBus.ObjectManager",
                               "GetManagedObjects", &err, &reply, "");
    if (r < 0 || !reply) {
        sd_bus_error_free(&err);
        return;
    }

    UdisksDev raw[64];
    int raw_n = 0;
    DriveInfo drives[32];
    int drv_n = 0;

    if (sd_bus_message_enter_container(reply, 'a', "{oa{sa{sv}}}") >= 0) {
        while (sd_bus_message_enter_container(reply, 'e', "oa{sa{sv}}") > 0) {
            const char *obj = NULL;
            if (sd_bus_message_read(reply, "o", &obj) < 0) break;

            UdisksDev blk;
            memset(&blk, 0, sizeof(blk));
            snprintf(blk.obj_path, sizeof(blk.obj_path), "%s", obj);
            DriveInfo drv;
            memset(&drv, 0, sizeof(drv));
            snprintf(drv.obj_path, sizeof(drv.obj_path), "%s", obj);
            bool has_fs = false, has_enc = false, has_drv = false;

            if (sd_bus_message_enter_container(reply, 'a', "{sa{sv}}") >= 0) {
                while (sd_bus_message_enter_container(reply, 'e', "sa{sv}") > 0) {
                    const char *iface = NULL;
                    if (sd_bus_message_read(reply, "s", &iface) < 0) break;
                    parse_props_dict(reply, iface, &blk, &has_fs, &has_enc, &drv, &has_drv);
                    sd_bus_message_exit_container(reply);
                }
                sd_bus_message_exit_container(reply);
            }
            if ((has_fs || has_enc) && raw_n < 64) raw[raw_n++] = blk;
            if (has_drv && drv_n < 32) drives[drv_n++] = drv;
            sd_bus_message_exit_container(reply);
        }
        sd_bus_message_exit_container(reply);
    }
    sd_bus_message_unref(reply);
    sd_bus_error_free(&err);

    /* Filter & merge drive metadata cleanly */
    uc->count = 0;
    for (int i = 0; i < raw_n && uc->count < MAX_UDISKS_DEVS; i++) {
        UdisksDev *d = &raw[i];
        if (d->hint_ignore) continue;
        if (strncmp(d->device_node, "/dev/zram", 9) == 0) continue;
        if (strcmp(d->fstype, "swap") == 0) continue;
        if (d->is_mounted && (strcmp(d->mount_point, "/boot") == 0 ||
                              strcmp(d->mount_point, "/boot/efi") == 0)) {
            continue;
        }
        /* Hide locked/unlocked backing LUKS container if already unlocked (show cleartext FS instead!) */
        if (d->is_encrypted && d->is_unlocked) continue;

        bool is_root = (d->is_mounted && strcmp(d->mount_point, "/") == 0);
        d->is_root = is_root;

        /* Attach parent Drive info (or crypto backing drive info) */
        const char *drv_path = d->drive_path;
        if ((!drv_path[0] || strcmp(drv_path, "/") == 0) && d->crypto_backing[0]) {
            for (int j = 0; j < raw_n; j++) {
                if (strcmp(raw[j].obj_path, d->crypto_backing) == 0) {
                    drv_path = raw[j].drive_path;
                    break;
                }
            }
        }
        const DriveInfo *di = NULL;
        for (int j = 0; j < drv_n; j++) {
            if (strcmp(drives[j].obj_path, drv_path) == 0) {
                di = &drives[j];
                break;
            }
        }
        if (di) {
            d->is_removable = di->removable;
            d->can_power_off = di->can_power_off;
        }
        if (is_root) {
            d->is_removable = false;
            d->can_power_off = false;
        }

        /* Skip unmounted/system internal partitions unless Root, removable, or non-root mounted media */
        if (!is_root && d->is_system && !d->is_removable && !d->is_mounted) continue;

        if (d->is_mounted && d->mount_point[0]) {
            struct statvfs sv;
            if (statvfs(d->mount_point, &sv) == 0) {
                d->avail_bytes = (uint64_t)sv.f_bavail * (uint64_t)sv.f_frsize;
            }
        }

        /* Build crisp display name */
        if (is_root) {
            snprintf(d->display_name, sizeof(d->display_name), "Root");
        } else if (d->label[0]) {
            memcpy(d->display_name, d->label, sizeof(d->label));
            d->display_name[sizeof(d->display_name) - 1] = '\0';
        } else if (di && di->model[0]) {
            snprintf(d->display_name, sizeof(d->display_name), "%s", di->model);
        } else {
            char sz[32];
            fs_format_size((off_t)d->size, sz, sizeof(sz));
            snprintf(d->display_name, sizeof(d->display_name), "%s %s",
                     sz, d->is_encrypted ? "Encrypted" : (d->fstype[0] ? d->fstype : "Volume"));
        }

        /* Place Root cleanly at index 0 so removable drives appear directly below it */
        if (is_root && uc->count > 0) {
            memmove(&uc->devs[1], &uc->devs[0], (size_t)uc->count * sizeof(UdisksDev));
            uc->devs[0] = *d;
            uc->count++;
        } else {
            uc->devs[uc->count++] = *d;
        }
    }

    if (uc->on_change) uc->on_change(uc->on_change_ud);
}

static int on_udisks_signal(sd_bus_message *m, void *ud, sd_bus_error *ret_err) {
    (void)m;
    (void)ret_err;
    UdisksClient *uc = ud;
    udisks_refresh_sync(uc);
    return 0;
}

UdisksClient *udisks_create(UdisksChangedCb on_change, void *ud) {
    UdisksClient *uc = calloc(1, sizeof(*uc));
    if (!uc) return NULL;
    uc->on_change = on_change;
    uc->on_change_ud = ud;

    if (sd_bus_open_system(&uc->bus) < 0) {
        free(uc);
        return NULL;
    }

    sd_bus_match_signal(uc->bus, &uc->slot_add, UDISKS_SVC, UDISKS_ROOT,
                        "org.freedesktop.DBus.ObjectManager", "InterfacesAdded",
                        on_udisks_signal, uc);
    sd_bus_match_signal(uc->bus, &uc->slot_rem, UDISKS_SVC, UDISKS_ROOT,
                        "org.freedesktop.DBus.ObjectManager", "InterfacesRemoved",
                        on_udisks_signal, uc);
    sd_bus_match_signal(uc->bus, &uc->slot_prop, UDISKS_SVC, NULL,
                        "org.freedesktop.DBus.Properties", "PropertiesChanged",
                        on_udisks_signal, uc);

    udisks_refresh_sync(uc);
    return uc;
}

void udisks_destroy(UdisksClient *uc) {
    if (!uc) return;
    if (uc->slot_add) sd_bus_slot_unref(uc->slot_add);
    if (uc->slot_rem) sd_bus_slot_unref(uc->slot_rem);
    if (uc->slot_prop) sd_bus_slot_unref(uc->slot_prop);
    if (uc->bus) sd_bus_unref(uc->bus);
    free(uc);
}

int udisks_get_fd(UdisksClient *uc) {
    if (!uc || !uc->bus) return -1;
    return sd_bus_get_fd(uc->bus);
}

void udisks_process(UdisksClient *uc) {
    if (!uc || !uc->bus) return;
    while (sd_bus_process(uc->bus, NULL) > 0) {}
}

int udisks_count(const UdisksClient *uc) {
    return uc ? uc->count : 0;
}

const UdisksDev *udisks_get(const UdisksClient *uc, int idx) {
    if (!uc || idx < 0 || idx >= uc->count) return NULL;
    return &uc->devs[idx];
}

const UdisksDev *udisks_find_by_path(const UdisksClient *uc, const char *obj_path) {
    if (!uc || !obj_path) return NULL;
    for (int i = 0; i < uc->count; i++) {
        if (strcmp(uc->devs[i].obj_path, obj_path) == 0) return &uc->devs[i];
    }
    return NULL;
}

typedef struct {
    UdisksClient *uc;
    UdisksActionCb cb;
    void *ud;
    char crypto_backing[256];
    char drive_path[256];
    bool can_power_off;
    int stage; /* 0=mount, 1=unlock->mount, 2=unmount->lock/poweroff, 3=lock->poweroff, 4=poweroff */
} AsyncCtx;

static int on_async_reply(sd_bus_message *m, void *userdata, sd_bus_error *ret_err) {
    (void)ret_err;
    AsyncCtx *ctx = userdata;
    const sd_bus_error *err = sd_bus_message_get_error(m);

    if (err && err->name) {
        const char *msg = err->message ? err->message : err->name;
        if (ctx->cb) ctx->cb(false, msg, ctx->ud);
        free(ctx);
        return 0;
    }

    if (ctx->stage == 0) {
        const char *mp = NULL;
        sd_bus_message_read(m, "s", &mp);
        udisks_refresh_sync(ctx->uc);
        if (ctx->cb) ctx->cb(true, mp ? mp : "", ctx->ud);
        free(ctx);
        return 0;
    }

    if (ctx->stage == 1) {
        const char *cleartext = NULL;
        if (sd_bus_message_read(m, "o", &cleartext) >= 0 && cleartext && cleartext[0]) {
            ctx->stage = 0;
            int r = sd_bus_call_method_async(ctx->uc->bus, NULL, UDISKS_SVC, cleartext,
                                             "org.freedesktop.UDisks2.Filesystem", "Mount",
                                             on_async_reply, ctx, "a{sv}", 0);
            if (r >= 0) return 0;
        }
        udisks_refresh_sync(ctx->uc);
        if (ctx->cb) ctx->cb(false, "Unlocked, but mount failed", ctx->ud);
        free(ctx);
        return 0;
    }

    if (ctx->stage == 2) {
        /* Unmount succeeded -> lock crypto if applicable -> power off if removable */
        if (ctx->crypto_backing[0]) {
            ctx->stage = 3;
            int r = sd_bus_call_method_async(ctx->uc->bus, NULL, UDISKS_SVC, ctx->crypto_backing,
                                             "org.freedesktop.UDisks2.Encrypted", "Lock",
                                             on_async_reply, ctx, "a{sv}", 0);
            if (r >= 0) return 0;
        }
        if (ctx->can_power_off && ctx->drive_path[0] && strcmp(ctx->drive_path, "/") != 0) {
            ctx->stage = 4;
            int r = sd_bus_call_method_async(ctx->uc->bus, NULL, UDISKS_SVC, ctx->drive_path,
                                             "org.freedesktop.UDisks2.Drive", "PowerOff",
                                             on_async_reply, ctx, "a{sv}", 0);
            if (r >= 0) return 0;
        }
        udisks_refresh_sync(ctx->uc);
        if (ctx->cb) ctx->cb(true, "Unmounted safely", ctx->ud);
        free(ctx);
        return 0;
    }

    if (ctx->stage == 3) {
        if (ctx->can_power_off && ctx->drive_path[0] && strcmp(ctx->drive_path, "/") != 0) {
            ctx->stage = 4;
            int r = sd_bus_call_method_async(ctx->uc->bus, NULL, UDISKS_SVC, ctx->drive_path,
                                             "org.freedesktop.UDisks2.Drive", "PowerOff",
                                             on_async_reply, ctx, "a{sv}", 0);
            if (r >= 0) return 0;
        }
        udisks_refresh_sync(ctx->uc);
        if (ctx->cb) ctx->cb(true, "Locked and unmounted", ctx->ud);
        free(ctx);
        return 0;
    }

    /* stage == 4: PowerOff finished */
    udisks_refresh_sync(ctx->uc);
    if (ctx->cb) ctx->cb(true, "Safe to remove device", ctx->ud);
    free(ctx);
    return 0;
}

bool udisks_mount_async(UdisksClient *uc, const char *obj_path, UdisksActionCb cb, void *ud) {
    if (!uc || !uc->bus || !obj_path) return false;
    AsyncCtx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return false;
    ctx->uc = uc;
    ctx->cb = cb;
    ctx->ud = ud;
    ctx->stage = 0;

    int r = sd_bus_call_method_async(uc->bus, NULL, UDISKS_SVC, obj_path,
                                     "org.freedesktop.UDisks2.Filesystem", "Mount",
                                     on_async_reply, ctx, "a{sv}", 0);
    if (r < 0) { free(ctx); return false; }
    return true;
}

bool udisks_unlock_and_mount_async(UdisksClient *uc, const char *obj_path, const char *passphrase,
                                   UdisksActionCb cb, void *ud) {
    if (!uc || !uc->bus || !obj_path || !passphrase) return false;
    AsyncCtx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return false;
    ctx->uc = uc;
    ctx->cb = cb;
    ctx->ud = ud;
    ctx->stage = 1;

    int r = sd_bus_call_method_async(uc->bus, NULL, UDISKS_SVC, obj_path,
                                     "org.freedesktop.UDisks2.Encrypted", "Unlock",
                                     on_async_reply, ctx, "sa{sv}", passphrase, 0);
    if (r < 0) { free(ctx); return false; }
    return true;
}

bool udisks_eject_async(UdisksClient *uc, const char *obj_path, UdisksActionCb cb, void *ud) {
    if (!uc || !uc->bus || !obj_path) return false;
    const UdisksDev *d = udisks_find_by_path(uc, obj_path);
    if (!d) return false;

    AsyncCtx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return false;
    ctx->uc = uc;
    ctx->cb = cb;
    ctx->ud = ud;
    snprintf(ctx->crypto_backing, sizeof(ctx->crypto_backing), "%s", d->crypto_backing);
    snprintf(ctx->drive_path, sizeof(ctx->drive_path), "%s", d->drive_path);
    ctx->can_power_off = d->can_power_off;
    ctx->stage = 2;

    int r = sd_bus_call_method_async(uc->bus, NULL, UDISKS_SVC, obj_path,
                                     "org.freedesktop.UDisks2.Filesystem", "Unmount",
                                     on_async_reply, ctx, "a{sv}", 0);
    if (r < 0) { free(ctx); return false; }
    return true;
}
