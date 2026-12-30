/*
 * btpick — Pure-Wayland BlueZ Bluetooth popover & device manager built on wl_card.h + sd-bus
 *
 * Compact mode (left-click): pill-anchored popover — power switch + paired/connected devices with hardware icons.
 * Full mode (--full / Tab):  centered modal — live discovery scan, on-demand org.bluez.Agent1 over sd-bus
 *   (supports 6-digit numeric comparison, keyboard PIN/passkey display & entry — 0 MB idle when closed!),
 *   and 2-step safe forget confirmation.
 */

#include "wl_card.h"
#include <pthread.h>
#include <systemd/sd-bus.h>

#define COMPACT_W  324.0
#define FULL_W     436.0
#define PAD_X      16.0
#define PAD_TOP    14.0
#define PAD_BOT    12.0
#define HDR_H      26.0
#define ROW_H      32.0
#define BTN_SZ     24.0
#define MAX_CARD_H 540.0
#define MAX_DEVS   32
#define MAX_NEARBY 12
#define AGENT_PATH "/org/voidrose/BtAgent"

typedef struct {
    char obj_path[128];
    char mac[24];
    char name[96];
    char icon[32];
    bool paired;
    bool connected;
    int battery; /* -1 if unknown */
    int rssi;
} BtDev;

typedef enum {
    PAIR_NONE = 0,
    PAIR_CONFIRM,  /* 6-digit passkey confirm/reject */
    PAIR_DISPLAY,  /* show passkey/PIN to type on BT keyboard */
    PAIR_INPUT,    /* user enters PIN/passkey */
} PairPromptKind;

typedef struct {
    bool full;
    sd_bus *bus;
    sd_bus_slot *bt_prop_slot;
    sd_bus_slot *bt_om_slot;
    sd_bus_slot *bt_owner_slot;
    bool bt_sig_dirty;
    char adapter_path[128];
    bool powered;
    bool discovering;

    BtDev paired[MAX_DEVS];
    int npaired;
    BtDev nearby[MAX_DEVS];
    int nnearby;

    pthread_mutex_t mu;
    pthread_cond_t pair_cv;
    char busy_mac[24];
    char busy_label[32];
    char err_mac[24];
    char err_label[32];
    double err_until_ms;
    bool dirty_from_worker;

    /* On-demand BlueZ Agent1 state (active only while --full is open -> 0 MB idle!) */
    bool agent_running;
    pthread_t agent_tid;
    PairPromptKind pair_kind;
    char pair_dev_name[96];
    char pair_code[32];
    char pair_input[32];
    size_t pair_input_len;
    int pair_reply; /* 0=pending, 1=accept, -1=reject */

    /* Layout & scrolling */
    double body_y, body_h, content_h, scroll_y, max_scroll;
    double paired_y[MAX_DEVS];
    double nearby_y[MAX_DEVS];
    double sw_x, sw_y, mode_x, mode_y, scan_x, scan_y;
    double ok_x, ok_y, ok_w, ok_h, rej_x, rej_y, rej_w, rej_h;

    /* Interaction */
    int kb_idx;
    int hov_paired, hov_forget, confirm_forget, hov_nearby;
    bool hov_switch, hov_mode, hov_scan, hov_ok, hov_rej;
} BtState;

static const char *bt_icon_glyph(const char *icon) {
    if (!icon || !icon[0]) return "󰂯";
    if (strstr(icon, "headset") || strstr(icon, "headphone")) return "󰋋";
    if (strstr(icon, "audio"))    return "󰓃";
    if (strstr(icon, "gaming") || strstr(icon, "joystick")) return "󰊴";
    if (strstr(icon, "keyboard")) return "󰌌";
    if (strstr(icon, "mouse") || strstr(icon, "tablet"))    return "󰍽";
    if (strstr(icon, "phone"))    return "󰏲";
    if (strstr(icon, "computer")) return "󰌢";
    return "󰂯";
}

static int cmp_paired(const void *a, const void *b) {
    const BtDev *da = (const BtDev *)a, *db = (const BtDev *)b;
    if (da->connected != db->connected) return db->connected - da->connected;
    return strcasecmp(da->name, db->name);
}

static int cmp_nearby(const void *a, const void *b) {
    const BtDev *da = (const BtDev *)a, *db = (const BtDev *)b;
    return db->rssi - da->rssi;
}

static void find_dev_name_by_path(const BtState *s, const char *path, char *out, size_t sz) {
    for (int i = 0; i < s->npaired; i++)
        if (strcmp(s->paired[i].obj_path, path) == 0) { snprintf(out, sz, "%s", s->paired[i].name); return; }
    for (int i = 0; i < s->nnearby; i++)
        if (strcmp(s->nearby[i].obj_path, path) == 0) { snprintf(out, sz, "%s", s->nearby[i].name); return; }
    snprintf(out, sz, "Bluetooth Device");
}

/* ---------- On-demand org.bluez.Agent1 (zero overhead when closed) ---------- */

static int agent_wait_decision(BtState *s) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 45;
    while (s->pair_reply == 0 && s->agent_running) {
        if (pthread_cond_timedwait(&s->pair_cv, &s->mu, &ts) == ETIMEDOUT) break;
    }
    int r = s->pair_reply;
    s->pair_kind = PAIR_NONE;
    s->dirty_from_worker = true;
    return r;
}

static int ag_release(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    return sd_bus_reply_method_return(m, "");
}

static int ag_cancel(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    BtState *s = (BtState *)ud;
    pthread_mutex_lock(&s->mu);
    s->pair_reply = -1;
    s->pair_kind = PAIR_NONE;
    s->dirty_from_worker = true;
    pthread_cond_broadcast(&s->pair_cv);
    pthread_mutex_unlock(&s->mu);
    return sd_bus_reply_method_return(m, "");
}

static int ag_auto_ok(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    return sd_bus_reply_method_return(m, "");
}

static int ag_request_confirmation(sd_bus_message *m, void *ud, sd_bus_error *err) {
    BtState *s = (BtState *)ud;
    const char *path = NULL;
    uint32_t passkey = 0;
    if (sd_bus_message_read(m, "ou", &path, &passkey) < 0) return -EINVAL;

    pthread_mutex_lock(&s->mu);
    find_dev_name_by_path(s, path, s->pair_dev_name, sizeof(s->pair_dev_name));
    snprintf(s->pair_code, sizeof(s->pair_code), "%03u %03u", passkey / 1000, passkey % 1000);
    s->pair_kind = PAIR_CONFIRM;
    s->pair_reply = 0;
    s->dirty_from_worker = true;
    int r = agent_wait_decision(s);
    pthread_mutex_unlock(&s->mu);

    if (r == 1) return sd_bus_reply_method_return(m, "");
    return sd_bus_error_set(err, "org.bluez.Error.Rejected", "Passkey rejected");
}

static int ag_display_passkey(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    BtState *s = (BtState *)ud;
    const char *path = NULL;
    uint32_t passkey = 0;
    uint16_t entered = 0;
    if (sd_bus_message_read(m, "ouq", &path, &passkey, &entered) < 0) return -EINVAL;
    pthread_mutex_lock(&s->mu);
    find_dev_name_by_path(s, path, s->pair_dev_name, sizeof(s->pair_dev_name));
    snprintf(s->pair_code, sizeof(s->pair_code), "%03u %03u", passkey / 1000, passkey % 1000);
    s->pair_kind = PAIR_DISPLAY;
    s->dirty_from_worker = true;
    pthread_mutex_unlock(&s->mu);
    return sd_bus_reply_method_return(m, "");
}

static int ag_display_pin(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    BtState *s = (BtState *)ud;
    const char *path = NULL, *pin = NULL;
    if (sd_bus_message_read(m, "os", &path, &pin) < 0) return -EINVAL;
    pthread_mutex_lock(&s->mu);
    find_dev_name_by_path(s, path, s->pair_dev_name, sizeof(s->pair_dev_name));
    snprintf(s->pair_code, sizeof(s->pair_code), "%.31s", pin ? pin : "");
    s->pair_kind = PAIR_DISPLAY;
    s->dirty_from_worker = true;
    pthread_mutex_unlock(&s->mu);
    return sd_bus_reply_method_return(m, "");
}

static int ag_request_pin(sd_bus_message *m, void *ud, sd_bus_error *err) {
    BtState *s = (BtState *)ud;
    const char *path = NULL;
    if (sd_bus_message_read(m, "o", &path) < 0) return -EINVAL;

    pthread_mutex_lock(&s->mu);
    find_dev_name_by_path(s, path, s->pair_dev_name, sizeof(s->pair_dev_name));
    s->pair_input[0] = '\0'; s->pair_input_len = 0;
    s->pair_kind = PAIR_INPUT;
    s->pair_reply = 0;
    s->dirty_from_worker = true;
    int r = agent_wait_decision(s);
    char pin[32];
    snprintf(pin, sizeof(pin), "%s", s->pair_input);
    pthread_mutex_unlock(&s->mu);

    if (r == 1 && pin[0]) return sd_bus_reply_method_return(m, "s", pin);
    return sd_bus_error_set(err, "org.bluez.Error.Rejected", "PIN entry cancelled");
}

static int ag_request_passkey(sd_bus_message *m, void *ud, sd_bus_error *err) {
    BtState *s = (BtState *)ud;
    const char *path = NULL;
    if (sd_bus_message_read(m, "o", &path) < 0) return -EINVAL;

    pthread_mutex_lock(&s->mu);
    find_dev_name_by_path(s, path, s->pair_dev_name, sizeof(s->pair_dev_name));
    s->pair_input[0] = '\0'; s->pair_input_len = 0;
    s->pair_kind = PAIR_INPUT;
    s->pair_reply = 0;
    s->dirty_from_worker = true;
    int r = agent_wait_decision(s);
    uint32_t pk = (uint32_t)strtoul(s->pair_input, NULL, 10);
    pthread_mutex_unlock(&s->mu);

    if (r == 1) return sd_bus_reply_method_return(m, "u", pk);
    return sd_bus_error_set(err, "org.bluez.Error.Rejected", "Passkey cancelled");
}

static const sd_bus_vtable bt_agent_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Release",             "",    "",  ag_release,              SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Cancel",              "",    "",  ag_cancel,               SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AuthorizeService",    "os",  "",  ag_auto_ok,              SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestAuthorization","o",   "",  ag_auto_ok,              SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestConfirmation", "ou",  "",  ag_request_confirmation, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("DisplayPasskey",      "ouq", "",  ag_display_passkey,      SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("DisplayPinCode",      "os",  "",  ag_display_pin,          SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestPinCode",      "o",   "s", ag_request_pin,          SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestPasskey",      "o",   "u", ag_request_passkey,      SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END
};

static void *bt_agent_thread(void *arg) {
    BtState *s = (BtState *)arg;
    sd_bus *ab = NULL;
    sd_bus_slot *slot = NULL;
    if (sd_bus_open_system(&ab) < 0 || !ab) return NULL;

    if (sd_bus_add_object_vtable(ab, &slot, AGENT_PATH, "org.bluez.Agent1", bt_agent_vtable, s) >= 0) {
        sd_bus_call_method(ab, "org.bluez", "/org/bluez", "org.bluez.AgentManager1",
                           "RegisterAgent", NULL, NULL, "os", AGENT_PATH, "KeyboardDisplay");
        sd_bus_call_method(ab, "org.bluez", "/org/bluez", "org.bluez.AgentManager1",
                           "RequestDefaultAgent", NULL, NULL, "o", AGENT_PATH);

        while (s->agent_running) {
            int r = sd_bus_process(ab, NULL);
            if (r < 0) break;
            if (r > 0) continue;
            sd_bus_wait(ab, 200000); /* 200ms wakeup to observe clean shutdown */
        }
        sd_bus_call_method(ab, "org.bluez", "/org/bluez", "org.bluez.AgentManager1",
                           "UnregisterAgent", NULL, NULL, "o", AGENT_PATH);
        sd_bus_slot_unref(slot);
    }
    sd_bus_unref(ab);
    return NULL;
}

static void start_agent(BtState *s) {
    if (s->agent_running) return;
    s->agent_running = true;
    if (pthread_create(&s->agent_tid, NULL, bt_agent_thread, s) != 0) s->agent_running = false;
}

static void stop_agent(BtState *s) {
    if (!s->agent_running) return;
    pthread_mutex_lock(&s->mu);
    s->agent_running = false;
    s->pair_reply = -1;
    pthread_cond_broadcast(&s->pair_cv);
    pthread_mutex_unlock(&s->mu);
    pthread_join(s->agent_tid, NULL);
}

/* ---------- BlueZ state refresh ---------- */

static void bt_refresh(BtState *s) {
    s->npaired = 0; s->nnearby = 0;
    s->adapter_path[0] = '\0'; s->powered = false; s->discovering = false;
    if (!s->bus) return;

    sd_bus_message *reply = NULL;
    if (sd_bus_call_method(s->bus, "org.bluez", "/", "org.freedesktop.DBus.ObjectManager",
                           "GetManagedObjects", NULL, &reply, "") < 0 || !reply) return;

    if (sd_bus_message_enter_container(reply, 'a', "{oa{sa{sv}}}") < 0) { sd_bus_message_unref(reply); return; }

    while (sd_bus_message_enter_container(reply, 'e', "oa{sa{sv}}") > 0) {
        const char *path = NULL;
        if (sd_bus_message_read_basic(reply, 'o', &path) < 0) break;

        bool is_adapter = false, is_dev = false;
        BtDev dev;
        memset(&dev, 0, sizeof(dev));
        dev.battery = -1; dev.rssi = -999;
        snprintf(dev.obj_path, sizeof(dev.obj_path), "%s", path);

        if (sd_bus_message_enter_container(reply, 'a', "{sa{sv}}") >= 0) {
            while (sd_bus_message_enter_container(reply, 'e', "sa{sv}") > 0) {
                const char *iface = NULL;
                if (sd_bus_message_read_basic(reply, 's', &iface) < 0) break;
                if (strcmp(iface, "org.bluez.Adapter1") == 0) {
                    is_adapter = true;
                    if (!s->adapter_path[0]) snprintf(s->adapter_path, sizeof(s->adapter_path), "%s", path);
                } else if (strcmp(iface, "org.bluez.Device1") == 0) {
                    is_dev = true;
                }

                if (sd_bus_message_enter_container(reply, 'a', "{sv}") >= 0) {
                    while (sd_bus_message_enter_container(reply, 'e', "sv") > 0) {
                        const char *prop = NULL;
                        if (sd_bus_message_read_basic(reply, 's', &prop) < 0) break;
                        const char *sig = NULL; char type = 0;
                        if (sd_bus_message_peek_type(reply, &type, &sig) > 0 && type == 'v') {
                            sd_bus_message_enter_container(reply, 'v', sig);
                            if (is_adapter && strcmp(iface, "org.bluez.Adapter1") == 0) {
                                int bv = 0;
                                if (strcmp(prop, "Powered") == 0 && strcmp(sig, "b") == 0) { sd_bus_message_read_basic(reply, 'b', &bv); s->powered = (bv != 0); }
                                else if (strcmp(prop, "Discovering") == 0 && strcmp(sig, "b") == 0) { sd_bus_message_read_basic(reply, 'b', &bv); s->discovering = (bv != 0); }
                                else sd_bus_message_skip(reply, sig);
                            } else if (strcmp(iface, "org.bluez.Device1") == 0) {
                                if (strcmp(prop, "Address") == 0 && strcmp(sig, "s") == 0) { const char *v = NULL; sd_bus_message_read_basic(reply, 's', &v); if (v) snprintf(dev.mac, sizeof(dev.mac), "%s", v); }
                                else if (strcmp(prop, "Alias") == 0 && strcmp(sig, "s") == 0) { const char *v = NULL; sd_bus_message_read_basic(reply, 's', &v); if (v && v[0]) snprintf(dev.name, sizeof(dev.name), "%s", v); }
                                else if (strcmp(prop, "Name") == 0 && strcmp(sig, "s") == 0) { const char *v = NULL; sd_bus_message_read_basic(reply, 's', &v); if (v && v[0] && !dev.name[0]) snprintf(dev.name, sizeof(dev.name), "%s", v); }
                                else if (strcmp(prop, "Icon") == 0 && strcmp(sig, "s") == 0) { const char *v = NULL; sd_bus_message_read_basic(reply, 's', &v); if (v && v[0]) snprintf(dev.icon, sizeof(dev.icon), "%s", v); }
                                else if (strcmp(prop, "Paired") == 0 && strcmp(sig, "b") == 0) { int bv = 0; sd_bus_message_read_basic(reply, 'b', &bv); dev.paired = (bv != 0); }
                                else if (strcmp(prop, "Connected") == 0 && strcmp(sig, "b") == 0) { int bv = 0; sd_bus_message_read_basic(reply, 'b', &bv); dev.connected = (bv != 0); }
                                else if (strcmp(prop, "RSSI") == 0 && strcmp(sig, "n") == 0) { int16_t rv = -999; sd_bus_message_read_basic(reply, 'n', &rv); dev.rssi = (int)rv; }
                                else sd_bus_message_skip(reply, sig);
                            } else if (strcmp(iface, "org.bluez.Battery1") == 0 && strcmp(prop, "Percentage") == 0 && strcmp(sig, "y") == 0) {
                                uint8_t pct = 0; sd_bus_message_read_basic(reply, 'y', &pct); dev.battery = (int)pct;
                            } else {
                                sd_bus_message_skip(reply, sig);
                            }
                            sd_bus_message_exit_container(reply);
                        }
                        sd_bus_message_exit_container(reply);
                    }
                    sd_bus_message_exit_container(reply);
                }
                sd_bus_message_exit_container(reply);
            }
            sd_bus_message_exit_container(reply);
        }

        if (is_dev && dev.mac[0]) {
            if (dev.paired || dev.connected) {
                if (!dev.name[0]) snprintf(dev.name, sizeof(dev.name), "%s", dev.mac);
                if (s->npaired < MAX_DEVS) s->paired[s->npaired++] = dev;
            } else if (dev.name[0] && strcmp(dev.name, dev.mac) != 0 && dev.rssi > -999) {
                bool looks_mac = (strlen(dev.name) == 17 && dev.name[2] == '-' && dev.name[5] == '-');
                if (!looks_mac && s->nnearby < MAX_DEVS) s->nearby[s->nnearby++] = dev;
            }
        }
        sd_bus_message_exit_container(reply);
    }

    sd_bus_message_exit_container(reply);
    sd_bus_message_unref(reply);
    if (s->npaired > 1) qsort(s->paired, (size_t)s->npaired, sizeof(BtDev), cmp_paired);
    if (s->nnearby > 1) qsort(s->nearby, (size_t)s->nnearby, sizeof(BtDev), cmp_nearby);
}

static void bt_set_powered(BtState *s, bool on) {
    if (!s->bus || !s->adapter_path[0]) return;
    sd_bus_set_property(s->bus, "org.bluez", s->adapter_path, "org.bluez.Adapter1", "Powered", NULL, "b", on ? 1 : 0);
}

static void bt_set_discovery(BtState *s, bool on) {
    if (!s->bus || !s->adapter_path[0]) return;
    if (on && !s->discovering) {
        if (sd_bus_call_method(s->bus, "org.bluez", s->adapter_path, "org.bluez.Adapter1", "StartDiscovery", NULL, NULL, "") >= 0) s->discovering = true;
    } else if (!on && s->discovering) {
        sd_bus_call_method(s->bus, "org.bluez", s->adapter_path, "org.bluez.Adapter1", "StopDiscovery", NULL, NULL, "");
        s->discovering = false;
    }
}

typedef struct {
    BtState *s;
    char obj_path[128], adapter_path[128], mac[24], name[96], icon[32];
    int action; /* 0=connect, 1=disconnect, 2=pair+connect, 3=remove */
} BtTask;

static void bt_notify_toast(const char *mac, const char *name, const char *body, const char *icon) {
    char sync_h[64];
    snprintf(sync_h, sizeof(sync_h), "string:x-canonical-private-synchronous:bt-%s", mac);
    pid_t p = fork();
    if (p == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        execlp("notify-send", "notify-send", "-a", "Bluetooth", "-h", sync_h,
               "-i", icon, "-t", "2800", name, body, NULL);
        _exit(127);
    }
}

static void *bt_worker(void *arg) {
    BtTask *t = (BtTask *)arg;
    sd_bus *b = NULL;
    int r = -1;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    if (sd_bus_open_system(&b) >= 0 && b) {
        if (t->action == 0)      r = sd_bus_call_method(b, "org.bluez", t->obj_path, "org.bluez.Device1", "Connect", &err, NULL, "");
        else if (t->action == 1) r = sd_bus_call_method(b, "org.bluez", t->obj_path, "org.bluez.Device1", "Disconnect", &err, NULL, "");
        else if (t->action == 2) {
            sd_bus_set_property(b, "org.bluez", t->obj_path, "org.bluez.Device1", "Trusted", NULL, "b", 1);
            r = sd_bus_call_method(b, "org.bluez", t->obj_path, "org.bluez.Device1", "Pair", &err, NULL, "");
            if (r >= 0) {
                sd_bus_error_free(&err);
                r = sd_bus_call_method(b, "org.bluez", t->obj_path, "org.bluez.Device1", "Connect", &err, NULL, "");
            }
        } else if (t->action == 3) {
            r = sd_bus_call_method(b, "org.bluez", t->adapter_path, "org.bluez.Adapter1", "RemoveDevice", &err, NULL, "o", t->obj_path);
        }
        sd_bus_error_free(&err);
        sd_bus_unref(b);
    }

    if (r >= 0 && t->name[0]) {
        if (t->action == 0 || t->action == 2) {
            const char *ico = "bluetooth-active";
            if (strstr(t->icon, "head")) ico = "audio-headphones";
            else if (strstr(t->icon, "gaming")) ico = "input-gaming";
            else if (strstr(t->icon, "keyboard")) ico = "input-keyboard";
            else if (strstr(t->icon, "mouse")) ico = "input-mouse";
            bt_notify_toast(t->mac, t->name, "Connected", ico);
        } else if (t->action == 1) {
            bt_notify_toast(t->mac, t->name, "Disconnected", "bluetooth-disabled");
        }
    }

    pthread_mutex_lock(&t->s->mu);
    t->s->busy_mac[0] = '\0';
    t->s->busy_label[0] = '\0';
    if (t->s->pair_kind == PAIR_DISPLAY) t->s->pair_kind = PAIR_NONE;
    if (r < 0 && t->action != 3) {
        snprintf(t->s->err_mac, sizeof(t->s->err_mac), "%s", t->mac);
        snprintf(t->s->err_label, sizeof(t->s->err_label), "failed");
        t->s->err_until_ms = wl_now_ms() + 2600.0;
    }
    t->s->dirty_from_worker = true;
    pthread_mutex_unlock(&t->s->mu);
    free(t);
    return NULL;
}

static void start_bt_task(WlCard *card, BtState *s, const BtDev *d, int action, const char *lbl) {
    pthread_mutex_lock(&s->mu);
    if (s->busy_mac[0]) { pthread_mutex_unlock(&s->mu); return; }
    snprintf(s->busy_mac, sizeof(s->busy_mac), "%s", d->mac);
    snprintf(s->busy_label, sizeof(s->busy_label), "%s", lbl);
    s->err_mac[0] = '\0';
    pthread_mutex_unlock(&s->mu);

    BtTask *t = calloc(1, sizeof(BtTask));
    t->s = s;
    snprintf(t->obj_path, sizeof(t->obj_path), "%s", d->obj_path);
    snprintf(t->adapter_path, sizeof(t->adapter_path), "%s", s->adapter_path);
    snprintf(t->mac, sizeof(t->mac), "%s", d->mac);
    snprintf(t->name, sizeof(t->name), "%.95s", d->name);
    snprintf(t->icon, sizeof(t->icon), "%.31s", d->icon);
    t->action = action;

    card->tick_ms = 250;
    pthread_t tid;
    if (pthread_create(&tid, NULL, bt_worker, t) == 0) pthread_detach(tid);
    else free(t);
    wl_card_redraw(card);
}

static int vis_nearby(const BtState *s) { return s->nnearby > MAX_NEARBY ? MAX_NEARBY : s->nnearby; }
static int total_kb_rows(const BtState *s) { return s->powered ? (s->npaired + (s->full ? vis_nearby(s) : 0)) : 0; }

static void sync_size(WlCard *card, BtState *s) {
    card->anchor = s->full ? WL_ANCHOR_CENTER : WL_ANCHOR_TOP_CURSOR;
    double w = s->full ? FULL_W : COMPACT_W;
    double bh = 0.0;

    pthread_mutex_lock(&s->mu);
    PairPromptKind pk = s->pair_kind;
    pthread_mutex_unlock(&s->mu);

    if (pk != PAIR_NONE) {
        bh = (pk == PAIR_DISPLAY) ? 74.0 : 108.0;
    } else if (!s->powered) {
        bh = 28.0;
    } else {
        int np = s->npaired > 0 ? s->npaired : 1;
        bh += np * (ROW_H + 2.0);
        if (s->full) {
            bh += 20.0 + 26.0;
            int nn = vis_nearby(s);
            if (nn == 0) nn = 1;
            bh += nn * (ROW_H + 2.0);
        }
    }

    s->content_h = bh;
    s->body_y = PAD_TOP + HDR_H + 4.0;
    double ideal_h = s->body_y + bh + PAD_BOT;
    double card_h = ideal_h > MAX_CARD_H ? MAX_CARD_H : ideal_h;
    s->body_h = card_h - s->body_y - PAD_BOT;
    s->max_scroll = (s->content_h > s->body_h) ? (s->content_h - s->body_h) : 0.0;
    if (s->scroll_y > s->max_scroll) s->scroll_y = s->max_scroll;
    if (s->scroll_y < 0.0) s->scroll_y = 0.0;

    int tot = total_kb_rows(s);
    if (s->kb_idx >= tot) s->kb_idx = tot - 1;
    wl_card_set_size(card, w, card_h);
}

static bool bt_sig_is_relevant(const BtState *s, sd_bus_message *m) {
    if (!m) return true;
    const char *mem = sd_bus_message_get_member(m);
    if (!mem) return true;
    if (strcmp(mem, "InterfacesAdded") == 0 ||
        strcmp(mem, "InterfacesRemoved") == 0 ||
        strcmp(mem, "NameOwnerChanged") == 0) {
        return true;
    }
    if (strcmp(mem, "PropertiesChanged") != 0) return false;
    const char *iface = NULL;
    if (sd_bus_message_read(m, "s", &iface) < 0 || !iface) return false;
    if (strcmp(iface, "org.bluez.Adapter1") == 0 ||
        strcmp(iface, "org.bluez.Battery1") == 0) {
        return true;
    }
    if (strcmp(iface, "org.bluez.Device1") != 0) return false;

    bool relevant = false;
    if (sd_bus_message_enter_container(m, 'a', "{sv}") >= 0) {
        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
            const char *k = NULL;
            if (sd_bus_message_read(m, "s", &k) >= 0 && k) {
                if (strcmp(k, "Connected") == 0 ||
                    strcmp(k, "Paired") == 0 ||
                    strcmp(k, "Alias") == 0 ||
                    strcmp(k, "Name") == 0 ||
                    (s->discovering && strcmp(k, "RSSI") == 0)) {
                    relevant = true;
                }
            }
            sd_bus_message_skip(m, "v");
            sd_bus_message_exit_container(m);
            if (relevant) break;
        }
        sd_bus_message_exit_container(m);
    }
    return relevant;
}

static int bt_on_signal(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    BtState *s = (BtState *)ud;
    if (bt_sig_is_relevant(s, m)) s->bt_sig_dirty = true;
    return 0;
}

static void bt_drain_bus(BtState *s) {
    if (!s || !s->bus) return;
    while (sd_bus_process(s->bus, NULL) > 0) {}
}

static void cb_before_loop(WlCard *card, void *ud) {
    BtState *s = (BtState *)ud;
    if (sd_bus_open_system(&s->bus) >= 0 && s->bus) {
        sd_bus_set_method_call_timeout(s->bus, 1500000ULL);
        sd_bus_add_match(s->bus, &s->bt_prop_slot,
                         "type='signal',sender='org.bluez',"
                         "interface='org.freedesktop.DBus.Properties',"
                         "member='PropertiesChanged'", bt_on_signal, s);
        sd_bus_add_match(s->bus, &s->bt_om_slot,
                         "type='signal',sender='org.bluez',"
                         "interface='org.freedesktop.DBus.ObjectManager'", bt_on_signal, s);
        sd_bus_add_match(s->bus, &s->bt_owner_slot,
                         "type='signal',sender='org.freedesktop.DBus',"
                         "interface='org.freedesktop.DBus',"
                         "member='NameOwnerChanged',arg0='org.bluez'", bt_on_signal, s);
        bt_refresh(s);
        if (s->full && s->powered) {
            start_agent(s);
            bt_set_discovery(s, true);
            card->tick_ms = 900;
        }
        bt_drain_bus(s);
        s->bt_sig_dirty = false;
        card->has_extra_fd = true;
        card->extra_fd = sd_bus_get_fd(s->bus);
    }
    sync_size(card, s);
}

static void cb_extra_fd(WlCard *card, void *ud) {
    BtState *s = (BtState *)ud;
    if (!s->bus) return;
    bool refreshed = false;
    for (int pass = 0; pass < 3; pass++) {
        s->bt_sig_dirty = false;
        bt_drain_bus(s);
        if (!s->bt_sig_dirty) break;
        bt_refresh(s);
        refreshed = true;
    }
    bt_drain_bus(s);
    if (refreshed) {
        sync_size(card, s);
        wl_card_redraw(card);
    }
}

static void cb_tick(WlCard *card, void *ud) {
    BtState *s = (BtState *)ud;
    bool was_dirty = false, busy = false, has_err = false, has_pair = false;
    double now = wl_now_ms();
    pthread_mutex_lock(&s->mu);
    was_dirty = s->dirty_from_worker;
    s->dirty_from_worker = false;
    busy = (s->busy_mac[0] != '\0');
    has_pair = (s->pair_kind != PAIR_NONE);
    if (s->err_mac[0] && now >= s->err_until_ms) { s->err_mac[0] = '\0'; was_dirty = true; }
    has_err = (s->err_mac[0] != '\0');
    pthread_mutex_unlock(&s->mu);

    if (was_dirty || (s->discovering && !has_pair)) {
        bt_refresh(s);
        bt_drain_bus(s);
        sync_size(card, s);
        wl_card_redraw(card);
    }
    if (!busy && !s->discovering && !has_err && !has_pair) card->tick_ms = 0;
    else if (busy || has_pair) card->tick_ms = 220;
    else card->tick_ms = 1200;
}

static void cb_draw(WlCard *card, cairo_t *cr, void *ud) {
    BtState *s = (BtState *)ud;
    const WlTheme *t = &card->theme;
    double x = PAD_X, w = card->card_w - 2.0 * PAD_X;
    double hy = PAD_TOP + HDR_H * 0.5 - 2.0;

    char bmac[24], blbl[32], emac[24], elbl[32], pdev[96], pcode[32], pinp[32];
    PairPromptKind pk;
    pthread_mutex_lock(&s->mu);
    snprintf(bmac, sizeof(bmac), "%s", s->busy_mac);
    snprintf(blbl, sizeof(blbl), "%s", s->busy_label);
    snprintf(emac, sizeof(emac), "%s", s->err_mac);
    snprintf(elbl, sizeof(elbl), "%s", s->err_label);
    pk = s->pair_kind;
    snprintf(pdev, sizeof(pdev), "%s", s->pair_dev_name);
    snprintf(pcode, sizeof(pcode), "%s", s->pair_code);
    snprintf(pinp, sizeof(pinp), "%s", s->pair_input);
    pthread_mutex_unlock(&s->mu);

    wl_draw_text(card, cr, "Bluetooth", x + 2.0, hy, 13.0, true, t->fg_bright, WL_ALIGN_LEFT);

    s->sw_x = x + w - 28.0; s->sw_y = hy - 7.5;
    wl_draw_switch(card, cr, s->sw_x, s->sw_y, s->powered, s->hov_switch);

    s->mode_x = s->sw_x - BTN_SZ - 8.0; s->mode_y = hy - BTN_SZ * 0.5;
    wl_draw_icon_btn(card, cr, s->full ? "󰊔" : "󰊓", s->mode_x, s->mode_y, BTN_SZ, 12.5, s->hov_mode, false);

    cairo_save(cr);
    cairo_rectangle(cr, 1.0, s->body_y - 2.0, card->card_w - 2.0, s->body_h + 4.0);
    cairo_clip(cr);

    double y = s->body_y - s->scroll_y;
    s->scan_x = s->scan_y = s->ok_x = s->rej_x = -1e6;

    if (pk != PAIR_NONE) {
        char title[128];
        snprintf(title, sizeof(title), "Pair %s", pdev);
        wl_draw_text_ellipsis(card, cr, title, x + 2.0, y + 10.0, w - 4.0, 12.5, true, t->fg_bright);
        y += 28.0;

        if (pk == PAIR_CONFIRM || pk == PAIR_DISPLAY) {
            wl_rounded_rect(cr, x, y, w, 38.0, t->inner_radius);
            wl_set_color(cr, t->surface);
            cairo_fill(cr);
            wl_draw_text(card, cr, pcode, x + w * 0.5, y + 19.0, 18.0, true, t->accent, WL_ALIGN_CENTER);
            y += 48.0;
            if (pk == PAIR_CONFIRM) {
                s->ok_w = 94.0; s->ok_h = 28.0; s->ok_x = x + w - s->ok_w; s->ok_y = y;
                s->rej_w = 84.0; s->rej_h = 28.0; s->rej_x = s->ok_x - s->rej_w - 8.0; s->rej_y = y;

                wl_rounded_rect(cr, s->rej_x, s->rej_y, s->rej_w, s->rej_h, t->inner_radius);
                wl_set_color(cr, s->hov_rej ? t->surface_hover : t->surface);
                cairo_fill(cr);
                wl_draw_text(card, cr, "Reject", s->rej_x + s->rej_w * 0.5, s->rej_y + 14.0, 11.5, false,
                             s->hov_rej ? t->fg_bright : t->muted, WL_ALIGN_CENTER);

                wl_rounded_rect(cr, s->ok_x, s->ok_y, s->ok_w, s->ok_h, t->inner_radius);
                wl_set_color(cr, s->hov_ok ? t->accent : t->surface_hover);
                cairo_fill(cr);
                wl_draw_text(card, cr, "Confirm", s->ok_x + s->ok_w * 0.5, s->ok_y + 14.0, 11.5, true,
                             s->hov_ok ? t->accent_fg : t->fg_bright, WL_ALIGN_CENTER);
            }
        } else {
            wl_rounded_rect(cr, x + 0.5, y + 0.5, w - 1.0, 34.0, t->inner_radius);
            wl_set_color(cr, t->bg); cairo_fill_preserve(cr);
            wl_set_color(cr, t->fg); cairo_set_line_width(cr, 1.0); cairo_stroke(cr);
            wl_draw_icon(card, cr, "❯", x + 14.0, y + 17.0, 12.0, true, t->fg_bright);
            double adv = 0.0;
            if (pinp[0]) adv = wl_draw_text(card, cr, pinp, x + 26.0, y + 17.0, 13.0, true, t->fg_bright, WL_ALIGN_LEFT);
            else wl_draw_text(card, cr, "Enter PIN / Passkey", x + 26.0, y + 17.0, 11.5, false, t->muted, WL_ALIGN_LEFT);
            wl_set_color(cr, t->fg_bright);
            cairo_rectangle(cr, floor(x + 26.0 + adv + 2.0), floor(y + 10.0), 1.5, 14.0);
            cairo_fill(cr);
            y += 44.0;
            s->ok_w = 94.0; s->ok_h = 28.0; s->ok_x = x + w - s->ok_w; s->ok_y = y;
            wl_rounded_rect(cr, s->ok_x, s->ok_y, s->ok_w, s->ok_h, t->inner_radius);
            wl_set_color(cr, s->hov_ok ? t->accent : t->surface_hover);
            cairo_fill(cr);
            wl_draw_text(card, cr, "Pair", s->ok_x + s->ok_w * 0.5, s->ok_y + 14.0, 11.5, true,
                         s->hov_ok ? t->accent_fg : t->fg_bright, WL_ALIGN_CENTER);
        }
    } else if (!s->powered) {
        wl_draw_text(card, cr, "Bluetooth is off", x + 8.0, y + 14.0, 12.0, false, t->muted, WL_ALIGN_LEFT);
    } else {
        if (s->npaired == 0) {
            wl_draw_text(card, cr, "No paired devices", x + 8.0, y + ROW_H * 0.5, 12.0, false, t->muted, WL_ALIGN_LEFT);
            y += ROW_H + 2.0;
        } else {
            for (int i = 0; i < s->npaired; i++) {
                s->paired_y[i] = y;
                BtDev *d = &s->paired[i];
                bool hot = (s->hov_paired == i || s->kb_idx == i);
                wl_draw_row_bg(card, cr, x, y, w, ROW_H, hot);
                double cy = y + ROW_H * 0.5;

                /* Unified dot-led row: left dot marks connected device */
                wl_draw_status_dot(card, cr, x + 11.0, cy, d->connected);

                bool show_forget = (s->full && (s->hov_paired == i || s->confirm_forget == i));
                double right_pad = (s->confirm_forget == i) ? 84.0 : (show_forget ? 64.0 : 54.0);
                wl_draw_text_ellipsis(card, cr, d->name, x + 24.0, cy, w - right_pad - 24.0, 12.0, d->connected,
                                      (d->connected || hot) ? t->fg_bright : t->fg);

                double meta_rx = show_forget ? (x + w - 30.0) : (x + w - 10.0);
                if (s->confirm_forget == i) {
                    double fw = 66.0, fh = 22.0;
                    wl_rounded_rect(cr, x + w - fw - 6.0, cy - fh * 0.5, fw, fh, 5.0);
                    wl_set_color(cr, t->accent);
                    cairo_fill(cr);
                    wl_draw_text(card, cr, "remove?", x + w - fw * 0.5 - 6.0, cy, 10.5, true, t->accent_fg, WL_ALIGN_CENTER);
                } else {
                    if (bmac[0] && strcmp(bmac, d->mac) == 0) {
                        wl_draw_text(card, cr, blbl, meta_rx, cy, 11.0, false, t->muted, WL_ALIGN_RIGHT);
                    } else if (emac[0] && strcmp(emac, d->mac) == 0) {
                        wl_draw_text(card, cr, elbl, meta_rx, cy, 11.0, false, t->warn, WL_ALIGN_RIGHT);
                    } else if (d->connected && d->battery >= 0) {
                        char bat[12];
                        snprintf(bat, sizeof(bat), "%d%%", d->battery);
                        wl_draw_text(card, cr, bat, meta_rx, cy, 11.0, false, t->muted, WL_ALIGN_RIGHT);
                    }
                    if (show_forget) {
                        wl_draw_icon(card, cr, "󰅖", x + w - 14.0, cy, 13.0, false,
                                     (s->hov_forget == i) ? t->accent : t->muted);
                    }
                }
                y += ROW_H + 2.0;
            }
        }

        if (s->full) {
            y += 8.0;
            wl_draw_divider(card, cr, x, y, w);
            y += 12.0;

            double nhy = y + 11.0;
            wl_draw_text(card, cr, "Nearby", x + 2.0, nhy, 12.5, true, t->fg_bright, WL_ALIGN_LEFT);
            s->scan_x = x + w - BTN_SZ; s->scan_y = nhy - BTN_SZ * 0.5;
            wl_draw_icon_btn(card, cr, "󰑐", s->scan_x, s->scan_y, BTN_SZ, 13.5, s->hov_scan, false);
            if (s->discovering && !s->hov_scan) {
                wl_draw_icon(card, cr, "󰑐", s->scan_x + BTN_SZ * 0.5, s->scan_y + BTN_SZ * 0.5, 13.5, false, t->fg_bright);
            }
            y += 26.0;

            int nn = vis_nearby(s);
            if (nn == 0) {
                wl_draw_text(card, cr, s->discovering ? "Searching…" : "No nearby devices",
                             x + 8.0, y + ROW_H * 0.5, 11.5, false, t->muted, WL_ALIGN_LEFT);
                y += ROW_H + 2.0;
            } else {
                for (int i = 0; i < nn; i++) {
                    s->nearby_y[i] = y;
                    BtDev *d = &s->nearby[i];
                    bool hot = (s->hov_nearby == i || s->kb_idx == s->npaired + i);
                    wl_draw_row_bg(card, cr, x, y, w, ROW_H, hot);
                    double cy = y + ROW_H * 0.5;
                    wl_draw_icon(card, cr, bt_icon_glyph(d->icon), x + 15.0, cy, 13.0, false,
                                 hot ? t->fg : t->muted);
                    wl_draw_text_ellipsis(card, cr, d->name, x + 31.0, cy, w - 88.0, 12.0, false,
                                          hot ? t->fg_bright : t->fg);
                    if (bmac[0] && strcmp(bmac, d->mac) == 0) {
                        wl_draw_text(card, cr, blbl, x + w - 10.0, cy, 11.0, false, t->muted, WL_ALIGN_RIGHT);
                    } else if (emac[0] && strcmp(emac, d->mac) == 0) {
                        wl_draw_text(card, cr, elbl, x + w - 10.0, cy, 11.0, false, t->warn, WL_ALIGN_RIGHT);
                    } else if (hot) {
                        wl_draw_text(card, cr, "pair", x + w - 10.0, cy, 11.0, false, t->muted, WL_ALIGN_RIGHT);
                    }
                    y += ROW_H + 2.0;
                }
            }
        }
    }

    cairo_restore(cr);
    wl_draw_scrollbar(card, cr, card->card_w - 6.0, s->body_y, s->body_h, s->scroll_y, s->max_scroll);
}

static bool hit(double cx, double cy, double x, double y, double w, double h) {
    return cx >= x && cx <= x + w && cy >= y && cy <= y + h;
}

static bool cb_motion(WlCard *card, double cx, double cy, void *ud) {
    BtState *s = (BtState *)ud;
    int op = s->hov_paired, of = s->hov_forget, on = s->hov_nearby;
    bool os = s->hov_switch, om = s->hov_mode, osc = s->hov_scan, ook = s->hov_ok, orej = s->hov_rej;

    s->hov_paired = -1; s->hov_forget = -1; s->hov_nearby = -1;
    s->hov_ok = hit(cx, cy, s->ok_x, s->ok_y, s->ok_w, s->ok_h);
    s->hov_rej = hit(cx, cy, s->rej_x, s->rej_y, s->rej_w, s->rej_h);
    s->hov_switch = hit(cx, cy, s->sw_x - 3, s->sw_y - 4, 34, 23);
    s->hov_mode   = hit(cx, cy, s->mode_x, s->mode_y, BTN_SZ, BTN_SZ);
    s->hov_scan   = (s->full && s->powered && cy >= s->body_y && cy <= s->body_y + s->body_h &&
                     hit(cx, cy, s->scan_x, s->scan_y, BTN_SZ, BTN_SZ));

    pthread_mutex_lock(&s->mu);
    PairPromptKind pk = s->pair_kind;
    pthread_mutex_unlock(&s->mu);

    if (pk == PAIR_NONE && s->powered && cy >= s->body_y && cy <= s->body_y + s->body_h &&
        cx >= PAD_X && cx <= card->card_w - PAD_X) {
        double fx0 = card->card_w - PAD_X - (s->confirm_forget >= 0 ? 74.0 : 28.0);
        for (int i = 0; i < s->npaired; i++) {
            if (cy >= s->paired_y[i] && cy <= s->paired_y[i] + ROW_H) {
                s->hov_paired = i;
                if (s->full && cx >= fx0) s->hov_forget = i;
                break;
            }
        }
        if (s->full && s->hov_paired < 0) {
            int nn = vis_nearby(s);
            for (int i = 0; i < nn; i++) {
                if (cy >= s->nearby_y[i] && cy <= s->nearby_y[i] + ROW_H) { s->hov_nearby = i; break; }
            }
        }
    }

    if (s->hov_paired >= 0 || s->hov_nearby >= 0) s->kb_idx = -1;

    if (op != s->hov_paired || of != s->hov_forget || on != s->hov_nearby || os != s->hov_switch ||
        om != s->hov_mode || osc != s->hov_scan || ook != s->hov_ok || orej != s->hov_rej) {
        wl_card_redraw(card);
    }
    return s->hov_paired >= 0 || s->hov_nearby >= 0 || s->hov_switch || s->hov_mode ||
           s->hov_scan || s->hov_ok || s->hov_rej;
}

static void toggle_full(WlCard *card, BtState *s) {
    s->full = !s->full;
    s->scroll_y = 0.0;
    s->kb_idx = -1;
    s->confirm_forget = -1;
    if (s->full && s->powered) {
        start_agent(s);
        bt_set_discovery(s, true);
        card->tick_ms = 900;
    } else {
        bt_set_discovery(s, false);
        stop_agent(s);
        card->tick_ms = 0;
    }
    bt_refresh(s);
    bt_drain_bus(s);
    sync_size(card, s);
}

static void toggle_scan(WlCard *card, BtState *s) {
    if (!s->powered) return;
    if (s->discovering) { bt_set_discovery(s, false); card->tick_ms = 0; }
    else { bt_set_discovery(s, true); card->tick_ms = 900; }
    wl_card_redraw(card);
}

static void reply_pair(WlCard *card, BtState *s, int dec) {
    pthread_mutex_lock(&s->mu);
    s->pair_reply = dec;
    s->pair_kind = PAIR_NONE;
    pthread_cond_broadcast(&s->pair_cv);
    pthread_mutex_unlock(&s->mu);
    sync_size(card, s);
}

static void cb_click(WlCard *card, double cx, double cy, uint32_t btn, void *ud) {
    (void)cx; (void)cy;
    BtState *s = (BtState *)ud;
    if (btn != BTN_LEFT) return;

    if (s->hov_ok)  { reply_pair(card, s, 1); return; }
    if (s->hov_rej) { reply_pair(card, s, -1); return; }

    if (s->hov_switch) {
        bt_set_powered(s, !s->powered);
        bt_refresh(s);
        if (s->full && s->powered) { start_agent(s); bt_set_discovery(s, true); card->tick_ms = 900; }
        bt_drain_bus(s);
        sync_size(card, s);
        return;
    }
    if (s->hov_mode) { toggle_full(card, s); return; }
    if (s->hov_scan) { toggle_scan(card, s); return; }

    if (s->hov_forget >= 0 && s->hov_forget < s->npaired) {
        if (s->confirm_forget == s->hov_forget) {
            int idx = s->hov_forget;
            s->confirm_forget = -1;
            start_bt_task(card, s, &s->paired[idx], 3, "removing…");
        } else {
            s->confirm_forget = s->hov_forget;
            wl_card_redraw(card);
        }
        return;
    }
    s->confirm_forget = -1;
    if (s->hov_paired >= 0 && s->hov_paired < s->npaired) {
        BtDev *d = &s->paired[s->hov_paired];
        start_bt_task(card, s, d, d->connected ? 1 : 0, d->connected ? "disconnecting…" : "connecting…");
        return;
    }
    if (s->full && s->hov_nearby >= 0 && s->hov_nearby < vis_nearby(s)) {
        start_bt_task(card, s, &s->nearby[s->hov_nearby], 2, "pairing…");
    }
}

static void cb_scroll(WlCard *card, double cx, double cy, double dy, void *ud) {
    (void)cx; (void)cy;
    BtState *s = (BtState *)ud;
    if (s->max_scroll <= 0.5) return;
    s->scroll_y = fmax(0.0, fmin(s->max_scroll, s->scroll_y + dy * 2.5));
    wl_card_redraw(card);
}

static void cb_key(WlCard *card, xkb_keysym_t sym, const char *utf8, bool ctrl, bool shift, void *ud) {
    (void)ctrl; (void)shift;
    BtState *s = (BtState *)ud;

    pthread_mutex_lock(&s->mu);
    PairPromptKind pk = s->pair_kind;
    pthread_mutex_unlock(&s->mu);

    if (pk == PAIR_CONFIRM) {
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) reply_pair(card, s, 1);
        else if (sym == XKB_KEY_Escape) reply_pair(card, s, -1);
        return;
    }
    if (pk == PAIR_INPUT) {
        if (sym == XKB_KEY_Escape) reply_pair(card, s, -1);
        else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) reply_pair(card, s, 1);
        else if (sym == XKB_KEY_BackSpace) {
            pthread_mutex_lock(&s->mu);
            if (s->pair_input_len > 0) s->pair_input[--s->pair_input_len] = '\0';
            pthread_mutex_unlock(&s->mu);
            wl_card_redraw(card);
        } else if (utf8[0] && (unsigned char)utf8[0] >= 0x20 && (unsigned char)utf8[0] <= 0x7e) {
            pthread_mutex_lock(&s->mu);
            if (s->pair_input_len + 1 < sizeof(s->pair_input)) {
                s->pair_input[s->pair_input_len++] = utf8[0];
                s->pair_input[s->pair_input_len] = '\0';
            }
            pthread_mutex_unlock(&s->mu);
            wl_card_redraw(card);
        }
        return;
    }

    int tot = total_kb_rows(s);
    switch (sym) {
        case XKB_KEY_Escape: case XKB_KEY_q: wl_card_quit(card); return;
        case XKB_KEY_Tab: toggle_full(card, s); return;
        case XKB_KEY_s: if (s->full) toggle_scan(card, s); return;
        case XKB_KEY_Down: case XKB_KEY_j:
            if (tot > 0) { s->kb_idx = (s->kb_idx + 1) % tot; s->hov_paired = -1; s->hov_nearby = -1; s->confirm_forget = -1; wl_card_redraw(card); }
            return;
        case XKB_KEY_Up: case XKB_KEY_k:
            if (tot > 0) { s->kb_idx = (s->kb_idx <= 0) ? (tot - 1) : (s->kb_idx - 1); s->hov_paired = -1; s->hov_nearby = -1; s->confirm_forget = -1; wl_card_redraw(card); }
            return;
        case XKB_KEY_Return: case XKB_KEY_KP_Enter: case XKB_KEY_space:
            if (s->kb_idx >= 0 && s->kb_idx < s->npaired) {
                BtDev *d = &s->paired[s->kb_idx];
                start_bt_task(card, s, d, d->connected ? 1 : 0, d->connected ? "disconnecting…" : "connecting…");
            } else if (s->full && s->kb_idx >= s->npaired && s->kb_idx < tot) {
                start_bt_task(card, s, &s->nearby[s->kb_idx - s->npaired], 2, "pairing…");
            }
            return;
        default: break;
    }
}

int main(int argc, char **argv) {
    double t0 = wl_now_ms();
    bool full = false, bench = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--full") == 0) full = true;
        else if (strcmp(argv[i], "--bench") == 0) bench = true;
    }

    BtState s;
    memset(&s, 0, sizeof(s));
    pthread_mutex_init(&s.mu, NULL);
    pthread_cond_init(&s.pair_cv, NULL);
    s.full = full;
    s.kb_idx = -1;
    s.hov_paired = -1; s.hov_forget = -1; s.confirm_forget = -1; s.hov_nearby = -1;

    WlCard card;
    memset(&card, 0, sizeof(card));
    card.app_name   = "btpick";
    card.mode_tag   = full ? "full" : "compact";
    card.anchor     = full ? WL_ANCHOR_CENTER : WL_ANCHOR_TOP_CURSOR;
    card.top_offset = 32.0;
    card.card_w     = full ? FULL_W : COMPACT_W;
    card.card_h     = 140.0;
    card.bench_mode = bench;
    card.t_start_ms = t0;
    card.ud = &s;
    card.cb = (WlCardCallbacks){
        .on_before_loop = cb_before_loop,
        .on_draw        = cb_draw,
        .on_motion      = cb_motion,
        .on_click       = cb_click,
        .on_scroll      = cb_scroll,
        .on_key         = cb_key,
        .on_tick        = cb_tick,
        .on_extra_fd    = cb_extra_fd,
    };

    int rc = wl_card_run(&card);
    bt_set_discovery(&s, false);
    stop_agent(&s);
    if (s.bt_prop_slot)  sd_bus_slot_unref(s.bt_prop_slot);
    if (s.bt_om_slot)    sd_bus_slot_unref(s.bt_om_slot);
    if (s.bt_owner_slot) sd_bus_slot_unref(s.bt_owner_slot);
    if (s.bus) sd_bus_unref(s.bus);
    pthread_cond_destroy(&s.pair_cv);
    pthread_mutex_destroy(&s.mu);
    return rc;
}
