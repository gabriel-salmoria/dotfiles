#define _GNU_SOURCE
#include "net_bt.h"
#include "util.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <systemd/sd-bus.h>
#include <time.h>
#include <unistd.h>

#define WG_PROFILES_TSV "/var/lib/wg-switch/profiles.tsv"
#define BT_AGENT_PATH   "/org/voidrose/wlset/BtAgent"

static void signal_efd(NetBtState *nb) {
    if (!nb || nb->efd < 0) return;
    uint64_t one = 1;
    ssize_t w = write(nb->efd, &one, sizeof(one));
    (void)w;
}

static void detect_wifi_dev(NetBtState *nb) {
    snprintf(nb->wifi_dev, sizeof(nb->wifi_dev), "wlan0");
    DIR *d = opendir("/sys/class/net");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char p[PATH_MAX];
        snprintf(p, sizeof(p), "/sys/class/net/%.255s/wireless", de->d_name);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(nb->wifi_dev, sizeof(nb->wifi_dev), "%.31s", de->d_name);
            break;
        }
    }
    closedir(d);
}

void net_bt_init(NetBtState *nb) {
    if (!nb) return;
    memset(nb, 0, sizeof(*nb));
    nb->efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    pthread_mutex_init(&nb->mu, NULL);
    pthread_cond_init(&nb->pair_cv, NULL);
    detect_wifi_dev(nb);
}

void net_bt_destroy(NetBtState *nb) {
    if (!nb) return;
    bt_agent_set_active(nb, false);
    if (nb->efd >= 0) { close(nb->efd); nb->efd = -1; }
    pthread_mutex_destroy(&nb->mu);
    pthread_cond_destroy(&nb->pair_cv);
}

int net_bt_get_fd(const NetBtState *nb) { return nb ? nb->efd : -1; }

bool net_bt_drain_done(NetBtState *nb, bool *out_audio_dirty) {
    if (!nb || nb->efd < 0) return false;
    uint64_t v = 0;
    ssize_t r = read(nb->efd, &v, sizeof(v));
    (void)r;
    pthread_mutex_lock(&nb->mu);
    bool dirty = nb->need_refresh;
    bool audio = nb->need_audio_refresh;
    nb->need_refresh = false;
    nb->need_audio_refresh = false;
    pthread_mutex_unlock(&nb->mu);
    if (out_audio_dirty) *out_audio_dirty = audio;
    return dirty || audio;
}

/* ---------- Wi-Fi Refresh ---------- */

static void load_wifi_station_details(NetBtState *nb) {
    nb->wifi_ipv4[0] = '\0';
    nb->wifi_freq[0] = '\0';
    nb->wifi_security[0] = '\0';
    nb->wifi_bitrate[0] = '\0';
    nb->wifi_rssi = 0;

    char *av[] = { "iwctl", "station", nb->wifi_dev, "show", NULL };
    char *raw = util_run_capture_argv(av);
    if (!raw) return;
    char *save = NULL;
    for (char *line = strtok_r(raw, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        util_strip_ansi(line);
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (strncmp(p, "IPv4 address", 12) == 0) {
            char *v = p + 12; util_trim_ws(v);
            snprintf(nb->wifi_ipv4, sizeof(nb->wifi_ipv4), "%.31s", v);
        } else if (strncmp(p, "Frequency", 9) == 0) {
            int mhz = atoi(p + 9);
            if (mhz >= 5000) snprintf(nb->wifi_freq, sizeof(nb->wifi_freq), "5 GHz (%d MHz)", mhz);
            else if (mhz >= 2400) snprintf(nb->wifi_freq, sizeof(nb->wifi_freq), "2.4 GHz (%d MHz)", mhz);
        } else if (strncmp(p, "Security", 8) == 0) {
            char *v = p + 8; util_trim_ws(v);
            snprintf(nb->wifi_security, sizeof(nb->wifi_security), "%.31s", v);
        } else if (strncmp(p, "RSSI", 4) == 0 && isspace((unsigned char)p[4])) {
            nb->wifi_rssi = atoi(p + 4);
        } else if (strncmp(p, "RxBitrate", 9) == 0) {
            int kbps = atoi(p + 9);
            if (kbps >= 1000) snprintf(nb->wifi_bitrate, sizeof(nb->wifi_bitrate), "%d Mbps", kbps / 1000);
        }
    }
    free(raw);
}

static int cmp_wifi(const void *a, const void *b) {
    const WifiNet *wa = a, *wb = b;
    if (wa->connected != wb->connected) return wa->connected ? -1 : 1;
    if (wa->known != wb->known) return wa->known ? -1 : 1;
    if (wa->rssi_dbm != wb->rssi_dbm) return (wa->rssi_dbm > wb->rssi_dbm) ? -1 : 1;
    return strcasecmp(wa->ssid, wb->ssid);
}

static int rssi_to_bars(int dbm) {
    if (dbm >= -55) return 4;
    if (dbm >= -67) return 3;
    if (dbm >= -78) return 2;
    return 1;
}

static void refresh_wifi_dbus(NetBtState *nb, sd_bus *bus) {
    nb->n_nets = 0;
    nb->wifi_powered = false;
    nb->wifi_scanning = false;
    nb->wifi_connected = false;
    nb->wifi_ssid[0] = '\0';
    nb->station_path[0] = '\0';
    nb->device_path[0] = '\0';
    if (!bus) return;

    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *rep = NULL;
    if (sd_bus_call_method(bus, "net.connman.iwd", "/",
                           "org.freedesktop.DBus.ObjectManager", "GetManagedObjects",
                           &err, &rep, "") < 0) {
        sd_bus_error_free(&err);
        return;
    }

    typedef struct { char path[256]; char name[64]; bool autoconn; } KnownInfo;
    KnownInfo knowns[32];
    int n_known = 0;
    char conn_path[256] = {0};

    if (sd_bus_message_enter_container(rep, 'a', "{oa{sa{sv}}}") >= 0) {
        while (sd_bus_message_enter_container(rep, 'e', "oa{sa{sv}}") > 0) {
            const char *obj = NULL;
            if (sd_bus_message_read(rep, "o", &obj) < 0) {
                sd_bus_message_skip(rep, "a{sa{sv}}");
                sd_bus_message_exit_container(rep);
                continue;
            }
            if (sd_bus_message_enter_container(rep, 'a', "{sa{sv}}") >= 0) {
                while (sd_bus_message_enter_container(rep, 'e', "sa{sv}") > 0) {
                    const char *iface = NULL;
                    sd_bus_message_read(rep, "s", &iface);
                    if (iface && strcmp(iface, "net.connman.iwd.Device") == 0) {
                        if (!nb->device_path[0]) snprintf(nb->device_path, sizeof(nb->device_path), "%.255s", obj);
                        if (sd_bus_message_enter_container(rep, 'a', "{sv}") >= 0) {
                            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                                const char *k = NULL; sd_bus_message_read(rep, "s", &k);
                                if (k && strcmp(k, "Powered") == 0) {
                                    int b = 0;
                                    if (sd_bus_message_enter_container(rep, 'v', "b") >= 0) {
                                        sd_bus_message_read(rep, "b", &b);
                                        if (b) nb->wifi_powered = true;
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else if (k && strcmp(k, "Name") == 0) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                                        if (sd_bus_message_read(rep, "s", &v) >= 0 && v && *v)
                                            snprintf(nb->wifi_dev, sizeof(nb->wifi_dev), "%.31s", v);
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else sd_bus_message_skip(rep, "v");
                                sd_bus_message_exit_container(rep);
                            }
                            sd_bus_message_exit_container(rep);
                        }
                    } else if (iface && strcmp(iface, "net.connman.iwd.Station") == 0) {
                        if (!nb->station_path[0]) snprintf(nb->station_path, sizeof(nb->station_path), "%.255s", obj);
                        if (sd_bus_message_enter_container(rep, 'a', "{sv}") >= 0) {
                            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                                const char *k = NULL; sd_bus_message_read(rep, "s", &k);
                                if (k && strcmp(k, "State") == 0) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                                        if (sd_bus_message_read(rep, "s", &v) >= 0 && v && strcmp(v, "connected") == 0)
                                            nb->wifi_connected = true;
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else if (k && strcmp(k, "Scanning") == 0) {
                                    int b = 0;
                                    if (sd_bus_message_enter_container(rep, 'v', "b") >= 0) {
                                        sd_bus_message_read(rep, "b", &b);
                                        nb->wifi_scanning = (b != 0);
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else if (k && strcmp(k, "ConnectedNetwork") == 0) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "o") >= 0) {
                                        if (sd_bus_message_read(rep, "o", &v) >= 0 && v)
                                            snprintf(conn_path, sizeof(conn_path), "%.255s", v);
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else sd_bus_message_skip(rep, "v");
                                sd_bus_message_exit_container(rep);
                            }
                            sd_bus_message_exit_container(rep);
                        }
                    } else if (iface && strcmp(iface, "net.connman.iwd.KnownNetwork") == 0 && n_known < 32) {
                        KnownInfo *kn = &knowns[n_known];
                        memset(kn, 0, sizeof(*kn));
                        snprintf(kn->path, sizeof(kn->path), "%.255s", obj);
                        kn->autoconn = true;
                        if (sd_bus_message_enter_container(rep, 'a', "{sv}") >= 0) {
                            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                                const char *k = NULL; sd_bus_message_read(rep, "s", &k);
                                if (k && strcmp(k, "Name") == 0) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                                        if (sd_bus_message_read(rep, "s", &v) >= 0 && v)
                                            snprintf(kn->name, sizeof(kn->name), "%.63s", v);
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else if (k && strcmp(k, "AutoConnect") == 0) {
                                    int b = 1;
                                    if (sd_bus_message_enter_container(rep, 'v', "b") >= 0) {
                                        sd_bus_message_read(rep, "b", &b);
                                        kn->autoconn = (b != 0);
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else sd_bus_message_skip(rep, "v");
                                sd_bus_message_exit_container(rep);
                            }
                            sd_bus_message_exit_container(rep);
                        }
                        if (kn->name[0]) n_known++;
                    } else if (iface && strcmp(iface, "net.connman.iwd.Network") == 0 && nb->n_nets < MAX_WIFI_NETS) {
                        WifiNet *wn = &nb->nets[nb->n_nets];
                        memset(wn, 0, sizeof(*wn));
                        snprintf(wn->obj_path, sizeof(wn->obj_path), "%.255s", obj);
                        wn->rssi_dbm = -99;
                        wn->bars = 1;
                        if (sd_bus_message_enter_container(rep, 'a', "{sv}") >= 0) {
                            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                                const char *k = NULL; sd_bus_message_read(rep, "s", &k);
                                if (k && strcmp(k, "Name") == 0) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                                        if (sd_bus_message_read(rep, "s", &v) >= 0 && v)
                                            snprintf(wn->ssid, sizeof(wn->ssid), "%.63s", v);
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else if (k && strcmp(k, "Type") == 0) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                                        if (sd_bus_message_read(rep, "s", &v) >= 0 && v) {
                                            snprintf(wn->security, sizeof(wn->security), "%.23s", v);
                                            wn->secured = (strcasecmp(v, "open") != 0);
                                        }
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else if (k && strcmp(k, "Connected") == 0) {
                                    int b = 0;
                                    if (sd_bus_message_enter_container(rep, 'v', "b") >= 0) {
                                        sd_bus_message_read(rep, "b", &b);
                                        wn->connected = (b != 0);
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else if (k && strcmp(k, "KnownNetwork") == 0) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "o") >= 0) {
                                        if (sd_bus_message_read(rep, "o", &v) >= 0 && v && *v) {
                                            wn->known = true;
                                            snprintf(wn->known_path, sizeof(wn->known_path), "%.255s", v);
                                        }
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else sd_bus_message_skip(rep, "v");
                                sd_bus_message_exit_container(rep);
                            }
                            sd_bus_message_exit_container(rep);
                        }
                        if (wn->ssid[0]) nb->n_nets++;
                    } else {
                        sd_bus_message_skip(rep, "a{sv}");
                    }
                    sd_bus_message_exit_container(rep);
                }
                sd_bus_message_exit_container(rep);
            }
            sd_bus_message_exit_container(rep);
        }
        sd_bus_message_exit_container(rep);
    }
    sd_bus_message_unref(rep);

    for (int i = 0; i < nb->n_nets; i++) {
        WifiNet *wn = &nb->nets[i];
        if (conn_path[0] && strcmp(wn->obj_path, conn_path) == 0) {
            wn->connected = true;
            snprintf(nb->wifi_ssid, sizeof(nb->wifi_ssid), "%.63s", wn->ssid);
        }
        for (int k = 0; k < n_known; k++) {
            if ((wn->known_path[0] && strcmp(wn->known_path, knowns[k].path) == 0) ||
                strcmp(wn->ssid, knowns[k].name) == 0) {
                wn->known = true;
                wn->autoconnect = knowns[k].autoconn;
                snprintf(wn->known_path, sizeof(wn->known_path), "%.255s", knowns[k].path);
                break;
            }
        }
    }

    if (nb->station_path[0]) {
        sd_bus_error e2 = SD_BUS_ERROR_NULL;
        sd_bus_message *r2 = NULL;
        if (sd_bus_call_method(bus, "net.connman.iwd", nb->station_path,
                               "net.connman.iwd.Station", "GetOrderedNetworks",
                               &e2, &r2, "") >= 0 && r2) {
            if (sd_bus_message_enter_container(r2, 'a', "(on)") >= 0) {
                const char *np = NULL;
                int16_t sig = 0;
                while (sd_bus_message_read(r2, "(on)", &np, &sig) > 0) {
                    if (!np) continue;
                    for (int i = 0; i < nb->n_nets; i++) {
                        if (strcmp(nb->nets[i].obj_path, np) == 0) {
                            nb->nets[i].rssi_dbm = (int)(sig / 100);
                            nb->nets[i].bars = rssi_to_bars(nb->nets[i].rssi_dbm);
                            break;
                        }
                    }
                }
                sd_bus_message_exit_container(r2);
            }
            sd_bus_message_unref(r2);
        } else {
            sd_bus_error_free(&e2);
        }
    }

    if (nb->n_nets > 1) qsort(nb->nets, (size_t)nb->n_nets, sizeof(WifiNet), cmp_wifi);
    if (nb->wifi_connected) load_wifi_station_details(nb);
}

/* ---------- VPN Refresh ---------- */

void net_bt_refresh_vpn(NetBtState *nb) {
    if (!nb) return;
    nb->n_vpns = 0;
    nb->vpn_connected = false;
    nb->vpn_iface[0] = '\0';
    nb->vpn_cc[0] = '\0';
    nb->vpn_label[0] = '\0';

    DIR *d = opendir("/sys/class/net");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.') continue;
            char p[PATH_MAX], buf[32] = {0};
            snprintf(p, sizeof(p), "/sys/class/net/%.255s/type", de->d_name);
            FILE *f = fopen(p, "r");
            if (f) {
                if (fgets(buf, sizeof(buf), f)) {
                    util_trim_ws(buf);
                    if (strcmp(buf, "65534") == 0) {
                        nb->vpn_connected = true;
                        snprintf(nb->vpn_iface, sizeof(nb->vpn_iface), "%.31s", de->d_name);
                    }
                }
                fclose(f);
            }
            if (nb->vpn_connected) break;
        }
        closedir(d);
    }

    FILE *f = fopen(WG_PROFILES_TSV, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f) && nb->n_vpns < MAX_VPN_PROFS) {
        char *t1 = strchr(line, '\t'); if (!t1) continue; *t1 = '\0';
        char *t2 = strchr(t1 + 1, '\t'); if (!t2) continue; *t2 = '\0';
        char *t3 = strchr(t2 + 1, '\t');
        if (t3) *t3 = '\0';
        VpnProf *vp = &nb->vpns[nb->n_vpns++];
        memset(vp, 0, sizeof(*vp));
        snprintf(vp->name, sizeof(vp->name), "%.31s", line);
        snprintf(vp->cc, sizeof(vp->cc), "%.15s", t1 + 1);
        snprintf(vp->label, sizeof(vp->label), "%.63s", t2 + 1);
        if (t3) snprintf(vp->ip, sizeof(vp->ip), "%.47s", t3 + 1);
        util_trim_ws(vp->name); util_trim_ws(vp->cc); util_trim_ws(vp->label); util_trim_ws(vp->ip);
        vp->active = (nb->vpn_connected && strcmp(vp->name, nb->vpn_iface) == 0);
        if (vp->active) {
            snprintf(nb->vpn_cc, sizeof(nb->vpn_cc), "%.15s", vp->cc);
            snprintf(nb->vpn_label, sizeof(nb->vpn_label), "%.63s", vp->label);
        }
    }
    fclose(f);
}

/* ---------- Bluetooth Refresh ---------- */

static int cmp_bt(const void *a, const void *b) {
    const BtDev *da = a, *db = b;
    if (da->connected != db->connected) return da->connected ? -1 : 1;
    if (da->paired != db->paired) return da->paired ? -1 : 1;
    return strcasecmp(da->alias, db->alias);
}

static void refresh_bt_dbus(NetBtState *nb, sd_bus *bus) {
    nb->n_bt_devs = 0;
    nb->bt_adapter_path[0] = '\0';
    nb->bt_powered = false;
    nb->bt_discoverable = false;
    nb->bt_discovering = false;
    if (!bus) return;

    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *rep = NULL;
    if (sd_bus_call_method(bus, "org.bluez", "/",
                           "org.freedesktop.DBus.ObjectManager", "GetManagedObjects",
                           &err, &rep, "") < 0) {
        sd_bus_error_free(&err);
        return;
    }

    if (sd_bus_message_enter_container(rep, 'a', "{oa{sa{sv}}}") >= 0) {
        while (sd_bus_message_enter_container(rep, 'e', "oa{sa{sv}}") > 0) {
            const char *obj = NULL;
            if (sd_bus_message_read(rep, "o", &obj) < 0) {
                sd_bus_message_skip(rep, "a{sa{sv}}");
                sd_bus_message_exit_container(rep);
                continue;
            }
            BtDev dev;
            memset(&dev, 0, sizeof(dev));
            dev.battery = -1;
            bool is_dev = false;
            if (sd_bus_message_enter_container(rep, 'a', "{sa{sv}}") >= 0) {
                while (sd_bus_message_enter_container(rep, 'e', "sa{sv}") > 0) {
                    const char *iface = NULL;
                    sd_bus_message_read(rep, "s", &iface);
                    if (iface && strcmp(iface, "org.bluez.Adapter1") == 0) {
                        if (!nb->bt_adapter_path[0]) snprintf(nb->bt_adapter_path, sizeof(nb->bt_adapter_path), "%.255s", obj);
                        if (sd_bus_message_enter_container(rep, 'a', "{sv}") >= 0) {
                            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                                const char *k = NULL; sd_bus_message_read(rep, "s", &k);
                                if (k && (strcmp(k, "Powered") == 0 || strcmp(k, "Discoverable") == 0 || strcmp(k, "Discovering") == 0)) {
                                    int b = 0;
                                    if (sd_bus_message_enter_container(rep, 'v', "b") >= 0) {
                                        sd_bus_message_read(rep, "b", &b);
                                        if (strcmp(k, "Powered") == 0) nb->bt_powered = (b != 0);
                                        else if (strcmp(k, "Discoverable") == 0) nb->bt_discoverable = (b != 0);
                                        else if (strcmp(k, "Discovering") == 0) nb->bt_discovering = (b != 0);
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else sd_bus_message_skip(rep, "v");
                                sd_bus_message_exit_container(rep);
                            }
                            sd_bus_message_exit_container(rep);
                        }
                    } else if (iface && strcmp(iface, "org.bluez.Device1") == 0) {
                        is_dev = true;
                        snprintf(dev.obj_path, sizeof(dev.obj_path), "%.255s", obj);
                        if (sd_bus_message_enter_container(rep, 'a', "{sv}") >= 0) {
                            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                                const char *k = NULL; sd_bus_message_read(rep, "s", &k);
                                if (k && strcmp(k, "Address") == 0) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                                        if (sd_bus_message_read(rep, "s", &v) >= 0 && v) snprintf(dev.addr, sizeof(dev.addr), "%.31s", v);
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else if (k && strcmp(k, "Alias") == 0) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                                        if (sd_bus_message_read(rep, "s", &v) >= 0 && v) snprintf(dev.alias, sizeof(dev.alias), "%.63s", v);
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else if (k && (strcmp(k, "Connected") == 0 || strcmp(k, "Paired") == 0 || strcmp(k, "Trusted") == 0)) {
                                    int b = 0;
                                    if (sd_bus_message_enter_container(rep, 'v', "b") >= 0) {
                                        sd_bus_message_read(rep, "b", &b);
                                        if (strcmp(k, "Connected") == 0) dev.connected = (b != 0);
                                        else if (strcmp(k, "Paired") == 0) dev.paired = (b != 0);
                                        else if (strcmp(k, "Trusted") == 0) dev.trusted = (b != 0);
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else sd_bus_message_skip(rep, "v");
                                sd_bus_message_exit_container(rep);
                            }
                            sd_bus_message_exit_container(rep);
                        }
                    } else if (iface && strcmp(iface, "org.bluez.Battery1") == 0) {
                        if (sd_bus_message_enter_container(rep, 'a', "{sv}") >= 0) {
                            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                                const char *k = NULL; sd_bus_message_read(rep, "s", &k);
                                if (k && strcmp(k, "Percentage") == 0) {
                                    uint8_t pct = 0;
                                    if (sd_bus_message_enter_container(rep, 'v', "y") >= 0) {
                                        if (sd_bus_message_read(rep, "y", &pct) >= 0) dev.battery = (int)pct;
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else sd_bus_message_skip(rep, "v");
                                sd_bus_message_exit_container(rep);
                            }
                            sd_bus_message_exit_container(rep);
                        }
                    } else {
                        sd_bus_message_skip(rep, "a{sv}");
                    }
                    sd_bus_message_exit_container(rep);
                }
                sd_bus_message_exit_container(rep);
            }
            if (is_dev && dev.alias[0] && (dev.paired || dev.connected || nb->bt_discovering) &&
                nb->n_bt_devs < MAX_BT_DEVS) {
                nb->bt_devs[nb->n_bt_devs++] = dev;
            }
            sd_bus_message_exit_container(rep);
        }
        sd_bus_message_exit_container(rep);
    }
    sd_bus_message_unref(rep);
    if (nb->n_bt_devs > 1) qsort(nb->bt_devs, (size_t)nb->n_bt_devs, sizeof(BtDev), cmp_bt);
}

void net_bt_load_lhdc_conf(NetBtState *nb) {
    nb->lhdc_quality = 0;
    nb->avrcp_hw_vol = false;
    char path[PATH_MAX];
    util_cfg_path(path, sizeof(path), "wireplumber/wireplumber.conf.d/51-bluez-lhdc.conf");
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "bluez5.enable-hw-volume") && strstr(line, "true")) nb->avrcp_hw_vol = true;
        else if (strstr(line, "bluez5.enable-hw-volume") && strstr(line, "false")) nb->avrcp_hw_vol = false;
        else if (strstr(line, "bluez5.a2dp.lhdc.quality")) {
            if (strstr(line, "\"high\"")) nb->lhdc_quality = 1;
            else if (strstr(line, "\"mid\"")) nb->lhdc_quality = 2;
            else if (strstr(line, "\"low\"")) nb->lhdc_quality = 3;
            else nb->lhdc_quality = 0;
        }
    }
    fclose(f);
}

void net_bt_refresh_wifi(NetBtState *nb) {
    if (!nb) return;
    sd_bus *bus = NULL;
    if (sd_bus_open_system(&bus) >= 0) {
        refresh_wifi_dbus(nb, bus);
        sd_bus_unref(bus);
    }
    nb->loaded = true;
}

void net_bt_refresh_bt(NetBtState *nb) {
    if (!nb) return;
    sd_bus *bus = NULL;
    if (sd_bus_open_system(&bus) >= 0) {
        refresh_bt_dbus(nb, bus);
        sd_bus_unref(bus);
    }
    net_bt_load_lhdc_conf(nb);
    nb->loaded = true;
}

void net_bt_refresh(NetBtState *nb) {
    if (!nb) return;
    sd_bus *bus = NULL;
    if (sd_bus_open_system(&bus) < 0) bus = NULL;
    refresh_wifi_dbus(nb, bus);
    net_bt_refresh_vpn(nb);
    refresh_bt_dbus(nb, bus);
    if (bus) sd_bus_unref(bus);
    net_bt_load_lhdc_conf(nb);
    nb->loaded = true;
}

/* ---------- Native BlueZ Agent1 (Zero Overhead: Only Active on Bluetooth Page) ---------- */

static void find_bt_alias_locked(NetBtState *nb, const char *path, char *out, size_t sz) {
    for (int i = 0; i < nb->n_bt_devs; i++) {
        if (strcmp(nb->bt_devs[i].obj_path, path) == 0 && nb->bt_devs[i].alias[0]) {
            snprintf(out, sz, "%.63s", nb->bt_devs[i].alias);
            return;
        }
    }
    const char *sl = strrchr(path, '/');
    snprintf(out, sz, "%.63s", sl ? sl + 1 : "Bluetooth Device");
}

static int agent_wait_locked(NetBtState *nb) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 45;
    while (nb->agent_running && nb->pair_reply == 0) {
        int r = pthread_cond_timedwait(&nb->pair_cv, &nb->mu, &ts);
        if (r == ETIMEDOUT) break;
    }
    int ans = nb->pair_reply;
    nb->bt_pair.kind = BT_PAIR_NONE;
    nb->need_refresh = true;
    signal_efd(nb);
    return ans;
}

static int ag_release(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    NetBtState *nb = ud;
    pthread_mutex_lock(&nb->mu);
    nb->bt_pair.kind = BT_PAIR_NONE;
    nb->pair_reply = -1;
    pthread_cond_broadcast(&nb->pair_cv);
    pthread_mutex_unlock(&nb->mu);
    return sd_bus_reply_method_return(m, "");
}

static int ag_cancel(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    NetBtState *nb = ud;
    pthread_mutex_lock(&nb->mu);
    nb->bt_pair.kind = BT_PAIR_NONE;
    nb->pair_reply = -1;
    nb->need_refresh = true;
    pthread_cond_broadcast(&nb->pair_cv);
    pthread_mutex_unlock(&nb->mu);
    signal_efd(nb);
    return sd_bus_reply_method_return(m, "");
}

static int ag_auto_ok(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    return sd_bus_reply_method_return(m, "");
}

static int ag_request_confirmation(sd_bus_message *m, void *ud, sd_bus_error *err) {
    NetBtState *nb = ud;
    const char *path = NULL;
    uint32_t passkey = 0;
    if (sd_bus_message_read(m, "ou", &path, &passkey) < 0) return -EINVAL;
    pthread_mutex_lock(&nb->mu);
    find_bt_alias_locked(nb, path, nb->bt_pair.dev_name, sizeof(nb->bt_pair.dev_name));
    snprintf(nb->bt_pair.code, sizeof(nb->bt_pair.code), "%03u %03u", passkey / 1000, passkey % 1000);
    nb->bt_pair.kind = BT_PAIR_CONFIRM;
    nb->pair_reply = 0;
    nb->need_refresh = true;
    signal_efd(nb);
    int r = agent_wait_locked(nb);
    pthread_mutex_unlock(&nb->mu);
    if (r == 1) return sd_bus_reply_method_return(m, "");
    return sd_bus_error_set(err, "org.bluez.Error.Rejected", "Rejected");
}

static int ag_display_passkey(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    NetBtState *nb = ud;
    const char *path = NULL;
    uint32_t passkey = 0;
    uint16_t entered = 0;
    if (sd_bus_message_read(m, "ouq", &path, &passkey, &entered) < 0) return -EINVAL;
    pthread_mutex_lock(&nb->mu);
    find_bt_alias_locked(nb, path, nb->bt_pair.dev_name, sizeof(nb->bt_pair.dev_name));
    snprintf(nb->bt_pair.code, sizeof(nb->bt_pair.code), "%03u %03u", passkey / 1000, passkey % 1000);
    nb->bt_pair.kind = BT_PAIR_DISPLAY;
    nb->need_refresh = true;
    pthread_mutex_unlock(&nb->mu);
    signal_efd(nb);
    return sd_bus_reply_method_return(m, "");
}

static int ag_display_pin(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    NetBtState *nb = ud;
    const char *path = NULL, *pin = NULL;
    if (sd_bus_message_read(m, "os", &path, &pin) < 0) return -EINVAL;
    pthread_mutex_lock(&nb->mu);
    find_bt_alias_locked(nb, path, nb->bt_pair.dev_name, sizeof(nb->bt_pair.dev_name));
    snprintf(nb->bt_pair.code, sizeof(nb->bt_pair.code), "%.31s", pin ? pin : "");
    nb->bt_pair.kind = BT_PAIR_DISPLAY;
    nb->need_refresh = true;
    pthread_mutex_unlock(&nb->mu);
    signal_efd(nb);
    return sd_bus_reply_method_return(m, "");
}

static int ag_request_pin(sd_bus_message *m, void *ud, sd_bus_error *err) {
    NetBtState *nb = ud;
    const char *path = NULL;
    if (sd_bus_message_read(m, "o", &path) < 0) return -EINVAL;
    pthread_mutex_lock(&nb->mu);
    find_bt_alias_locked(nb, path, nb->bt_pair.dev_name, sizeof(nb->bt_pair.dev_name));
    nb->bt_pair.code[0] = '\0';
    nb->bt_pair.kind = BT_PAIR_INPUT;
    nb->pair_reply = 0;
    nb->pair_input[0] = '\0';
    nb->need_refresh = true;
    signal_efd(nb);
    int r = agent_wait_locked(nb);
    char pin[32];
    snprintf(pin, sizeof(pin), "%.31s", nb->pair_input);
    explicit_bzero(nb->pair_input, sizeof(nb->pair_input));
    pthread_mutex_unlock(&nb->mu);
    if (r == 1 && pin[0]) return sd_bus_reply_method_return(m, "s", pin);
    return sd_bus_error_set(err, "org.bluez.Error.Rejected", "Cancelled");
}

static int ag_request_passkey(sd_bus_message *m, void *ud, sd_bus_error *err) {
    NetBtState *nb = ud;
    const char *path = NULL;
    if (sd_bus_message_read(m, "o", &path) < 0) return -EINVAL;
    pthread_mutex_lock(&nb->mu);
    find_bt_alias_locked(nb, path, nb->bt_pair.dev_name, sizeof(nb->bt_pair.dev_name));
    nb->bt_pair.code[0] = '\0';
    nb->bt_pair.kind = BT_PAIR_INPUT;
    nb->pair_reply = 0;
    nb->pair_input[0] = '\0';
    nb->need_refresh = true;
    signal_efd(nb);
    int r = agent_wait_locked(nb);
    uint32_t pk = (uint32_t)strtoul(nb->pair_input, NULL, 10);
    explicit_bzero(nb->pair_input, sizeof(nb->pair_input));
    pthread_mutex_unlock(&nb->mu);
    if (r == 1) return sd_bus_reply_method_return(m, "u", pk);
    return sd_bus_error_set(err, "org.bluez.Error.Rejected", "Cancelled");
}

static const sd_bus_vtable BT_AGENT_VT[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Release",              "",    "",  ag_release,              SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Cancel",               "",    "",  ag_cancel,               SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AuthorizeService",     "os",  "",  ag_auto_ok,              SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestAuthorization", "o",   "",  ag_auto_ok,              SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestConfirmation",  "ou",  "",  ag_request_confirmation, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("DisplayPasskey",       "ouq", "",  ag_display_passkey,      SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("DisplayPinCode",       "os",  "",  ag_display_pin,          SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestPinCode",       "o",   "s", ag_request_pin,          SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestPasskey",       "o",   "u", ag_request_passkey,      SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END
};

static void *bt_agent_thread(void *arg) {
    NetBtState *nb = arg;
    sd_bus *ab = NULL;
    sd_bus_slot *slot = NULL;
    if (sd_bus_open_system(&ab) < 0 || !ab) return NULL;
    if (sd_bus_add_object_vtable(ab, &slot, BT_AGENT_PATH, "org.bluez.Agent1", BT_AGENT_VT, nb) >= 0) {
        sd_bus_call_method(ab, "org.bluez", "/org/bluez", "org.bluez.AgentManager1",
                           "RegisterAgent", NULL, NULL, "os", BT_AGENT_PATH, "KeyboardDisplay");
        sd_bus_call_method(ab, "org.bluez", "/org/bluez", "org.bluez.AgentManager1",
                           "RequestDefaultAgent", NULL, NULL, "o", BT_AGENT_PATH);
        while (nb->agent_running) {
            int r = sd_bus_process(ab, NULL);
            if (r < 0) break;
            if (r > 0) continue;
            sd_bus_wait(ab, 200000);
        }
        sd_bus_call_method(ab, "org.bluez", "/org/bluez", "org.bluez.AgentManager1",
                           "UnregisterAgent", NULL, NULL, "o", BT_AGENT_PATH);
        sd_bus_slot_unref(slot);
    }
    sd_bus_unref(ab);
    return NULL;
}

void bt_agent_set_active(NetBtState *nb, bool active) {
    if (!nb) return;
    if (active && !nb->agent_running) {
        nb->agent_running = true;
        if (pthread_create(&nb->agent_tid, NULL, bt_agent_thread, nb) != 0) nb->agent_running = false;
    } else if (!active && nb->agent_running) {
        pthread_mutex_lock(&nb->mu);
        nb->agent_running = false;
        nb->bt_pair.kind = BT_PAIR_NONE;
        nb->pair_reply = -1;
        pthread_cond_broadcast(&nb->pair_cv);
        pthread_mutex_unlock(&nb->mu);
        pthread_join(nb->agent_tid, NULL);
    }
}

bool bt_get_pair_prompt(NetBtState *nb, BtPairPrompt *out) {
    if (!nb || !out) return false;
    pthread_mutex_lock(&nb->mu);
    *out = nb->bt_pair;
    pthread_mutex_unlock(&nb->mu);
    return out->kind != BT_PAIR_NONE;
}

void bt_pair_respond(NetBtState *nb, bool accept, const char *pin) {
    if (!nb) return;
    pthread_mutex_lock(&nb->mu);
    if (pin && *pin) snprintf(nb->pair_input, sizeof(nb->pair_input), "%.31s", pin);
    nb->pair_reply = accept ? 1 : -1;
    nb->bt_pair.kind = BT_PAIR_NONE;
    pthread_cond_broadcast(&nb->pair_cv);
    pthread_mutex_unlock(&nb->mu);
}

/* ---------- Async Worker Tasks (Zero UI Freeze) ---------- */

typedef struct {
    NetBtState *nb;
    int kind; /* 0=wifi_conn, 1=wifi_forget, 2=vpn_rm, 3=bt_act, 4=bt_unpair */
    char dev[32];
    char a[256];
    char b[192];
    bool flag;
} AsyncTask;

static void *async_worker(void *arg) {
    AsyncTask *t = arg;
    NetBtState *nb = t->nb;
    int rc = 0;

    if (t->kind == 0) {
        const char *cmd = t->flag ? "connect-hidden" : "connect";
        if (t->b[0]) {
            char *av[] = { "iwctl", "--passphrase", t->b, "station", t->dev, (char *)cmd, t->a, NULL };
            rc = util_run_wait_rc(av);
        } else {
            char *av[] = { "iwctl", "station", t->dev, (char *)cmd, t->a, NULL };
            rc = util_run_wait_rc(av);
        }
        explicit_bzero(t->b, sizeof(t->b));
        pthread_mutex_lock(&nb->mu);
        nb->wifi_busy_ssid[0] = '\0';
        if (rc != 0) snprintf(nb->wifi_err, sizeof(nb->wifi_err), "Connection failed for %.48s", t->a);
        else nb->wifi_err[0] = '\0';
        nb->need_refresh = true;
        pthread_mutex_unlock(&nb->mu);
        signal_efd(nb);
    } else if (t->kind == 1) {
        char *av[] = { "iwctl", "known-networks", t->a, "forget", NULL };
        util_run_wait_rc(av);
        pthread_mutex_lock(&nb->mu);
        nb->need_refresh = true;
        pthread_mutex_unlock(&nb->mu);
        signal_efd(nb);
    } else if (t->kind == 2) {
        char *av[] = { "sudo", "-n", "/usr/local/bin/wg-switch", "remove", t->a, NULL };
        util_run_wait_rc(av);
        pthread_mutex_lock(&nb->mu);
        nb->need_refresh = true;
        pthread_mutex_unlock(&nb->mu);
        signal_efd(nb);
    } else if (t->kind == 3) {
        /* Bluetooth connect / disconnect / pair+trust+connect */
        sd_bus *bus = NULL;
        sd_bus_error err = SD_BUS_ERROR_NULL;
        bool ok = false;
        if (sd_bus_open_system(&bus) >= 0 && bus) {
            if (t->flag) {
                /* Disconnect */
                ok = sd_bus_call_method(bus, "org.bluez", t->a, "org.bluez.Device1",
                                        "Disconnect", &err, NULL, "") >= 0;
            } else {
                if (t->b[0] == 'P') {
                    /* Pair first, then Trust, then Connect */
                    if (sd_bus_call_method(bus, "org.bluez", t->a, "org.bluez.Device1",
                                           "Pair", &err, NULL, "") >= 0) {
                        sd_bus_set_property(bus, "org.bluez", t->a, "org.bluez.Device1",
                                            "Trusted", NULL, "b", 1);
                        ok = sd_bus_call_method(bus, "org.bluez", t->a, "org.bluez.Device1",
                                                "Connect", &err, NULL, "") >= 0;
                    }
                } else {
                    ok = sd_bus_call_method(bus, "org.bluez", t->a, "org.bluez.Device1",
                                            "Connect", &err, NULL, "") >= 0;
                }
            }
            sd_bus_unref(bus);
        }
        pthread_mutex_lock(&nb->mu);
        nb->bt_busy_addr[0] = '\0';
        nb->bt_pair.kind = BT_PAIR_NONE;
        if (!ok && err.message) snprintf(nb->bt_err, sizeof(nb->bt_err), "%.95s", err.message);
        else nb->bt_err[0] = '\0';
        nb->need_refresh = true;
        nb->need_audio_refresh = true;
        pthread_mutex_unlock(&nb->mu);
        sd_bus_error_free(&err);
        signal_efd(nb);
    } else if (t->kind == 4) {
        char *av[] = { "bluetoothctl", "remove", t->a, NULL };
        util_run_wait_rc(av);
        pthread_mutex_lock(&nb->mu);
        nb->need_refresh = true;
        nb->need_audio_refresh = true;
        pthread_mutex_unlock(&nb->mu);
        signal_efd(nb);
    }

    explicit_bzero(t, sizeof(*t));
    free(t);
    return NULL;
}

static void launch_task(AsyncTask *t) {
    pthread_t tid;
    if (pthread_create(&tid, NULL, async_worker, t) == 0) pthread_detach(tid);
    else { explicit_bzero(t, sizeof(*t)); free(t); }
}

/* ---------- Mutators ---------- */

void net_wifi_set_powered(NetBtState *nb, bool on) {
    if (!nb) return;
    nb->wifi_powered = on;
    char *av[] = { "iwctl", "device", nb->wifi_dev, "set-property", "Powered", on ? "on" : "off", NULL };
    util_spawn_bg(av);
}

void net_wifi_scan(NetBtState *nb) {
    if (!nb) return;
    nb->wifi_scanning = true;
    char *av[] = { "iwctl", "station", nb->wifi_dev, "scan", NULL };
    util_spawn_bg(av);
}

void net_wifi_connect_ssid(NetBtState *nb, const char *ssid, const char *passphrase, bool hidden) {
    if (!nb || !ssid || !*ssid) return;
    AsyncTask *t = calloc(1, sizeof(*t));
    if (!t) return;
    t->nb = nb;
    t->kind = 0;
    t->flag = hidden;
    snprintf(t->dev, sizeof(t->dev), "%.31s", nb->wifi_dev[0] ? nb->wifi_dev : "wlan0");
    snprintf(t->a, sizeof(t->a), "%.63s", ssid);
    if (passphrase && *passphrase) snprintf(t->b, sizeof(t->b), "%.191s", passphrase);
    pthread_mutex_lock(&nb->mu);
    snprintf(nb->wifi_busy_ssid, sizeof(nb->wifi_busy_ssid), "%.63s", ssid);
    nb->wifi_err[0] = '\0';
    pthread_mutex_unlock(&nb->mu);
    launch_task(t);
}

void net_wifi_disconnect(NetBtState *nb) {
    if (!nb) return;
    char *av[] = { "iwctl", "station", nb->wifi_dev, "disconnect", NULL };
    util_spawn_bg(av);
}

void net_wifi_toggle_autoconnect(NetBtState *nb, int idx) {
    if (!nb || idx < 0 || idx >= nb->n_nets || !nb->nets[idx].known) return;
    bool next = !nb->nets[idx].autoconnect;
    nb->nets[idx].autoconnect = next;
    char *av[] = { "iwctl", "known-networks", nb->nets[idx].ssid, "set-property", "AutoConnect", next ? "yes" : "no", NULL };
    util_spawn_bg(av);
}

void net_wifi_forget(NetBtState *nb, int idx) {
    if (!nb || idx < 0 || idx >= nb->n_nets || !nb->nets[idx].known) return;
    AsyncTask *t = calloc(1, sizeof(*t));
    if (!t) return;
    t->nb = nb;
    t->kind = 1;
    snprintf(t->a, sizeof(t->a), "%.63s", nb->nets[idx].ssid);
    launch_task(t);
}

/* Argv-safe WireGuard helper: zero shell interpolation of profile names */
static void run_wg_bg(const char *subcmd, const char *arg) {
    char pid_s[24];
    snprintf(pid_s, sizeof(pid_s), "%d", (int)getpid());
    if (arg) {
        char *av[] = { "sh", "-c",
            "sudo -n /usr/local/bin/wg-switch \"$1\" \"$2\" >/dev/null 2>&1; "
            "pkill -x -RTMIN+10 wlbar 2>/dev/null || true; "
            "kill -RTMIN+10 \"$3\" 2>/dev/null || true",
            "_", (char *)subcmd, (char *)arg, pid_s, NULL };
        util_spawn_bg(av);
    } else {
        char *av[] = { "sh", "-c",
            "sudo -n /usr/local/bin/wg-switch \"$1\" >/dev/null 2>&1; "
            "pkill -x -RTMIN+10 wlbar 2>/dev/null || true; "
            "kill -RTMIN+10 \"$2\" 2>/dev/null || true",
            "_", (char *)subcmd, pid_s, NULL };
        util_spawn_bg(av);
    }
}

void net_vpn_up(NetBtState *nb, int idx) {
    if (!nb || idx < 0 || idx >= nb->n_vpns) return;
    nb->vpn_connected = true;
    snprintf(nb->vpn_iface, sizeof(nb->vpn_iface), "%.31s", nb->vpns[idx].name);
    snprintf(nb->vpn_cc, sizeof(nb->vpn_cc), "%.15s", nb->vpns[idx].cc);
    snprintf(nb->vpn_label, sizeof(nb->vpn_label), "%.63s", nb->vpns[idx].label);
    for (int i = 0; i < nb->n_vpns; i++) nb->vpns[i].active = (i == idx);
    run_wg_bg("up", nb->vpns[idx].name);
}

void net_vpn_down(NetBtState *nb) {
    if (!nb) return;
    nb->vpn_connected = false;
    for (int i = 0; i < nb->n_vpns; i++) nb->vpns[i].active = false;
    run_wg_bg("down", NULL);
}

void net_vpn_fastest(NetBtState *nb) {
    (void)nb;
    run_wg_bg("fastest", NULL);
}

void net_vpn_remove(NetBtState *nb, int idx) {
    if (!nb || idx < 0 || idx >= nb->n_vpns) return;
    AsyncTask *t = calloc(1, sizeof(*t));
    if (!t) return;
    t->nb = nb;
    t->kind = 2;
    snprintf(t->a, sizeof(t->a), "%.31s", nb->vpns[idx].name);
    launch_task(t);
}

void bt_set_powered(NetBtState *nb, bool on) {
    if (!nb) return;
    nb->bt_powered = on;
    char *av[] = { "bluetoothctl", "power", on ? "on" : "off", NULL };
    util_spawn_bg(av);
}

void bt_set_discoverable(NetBtState *nb, bool on) {
    if (!nb) return;
    nb->bt_discoverable = on;
    char *av[] = { "bluetoothctl", "discoverable", on ? "on" : "off", NULL };
    util_spawn_bg(av);
}

void bt_set_scanning(NetBtState *nb, bool on) {
    if (!nb || !nb->bt_adapter_path[0]) return;
    sd_bus *bus = NULL;
    if (sd_bus_open_system(&bus) >= 0) {
        sd_bus_call_method(bus, "org.bluez", nb->bt_adapter_path, "org.bluez.Adapter1",
                           on ? "StartDiscovery" : "StopDiscovery", NULL, NULL, "");
        sd_bus_unref(bus);
        nb->bt_discovering = on;
    }
}

void bt_toggle_connect(NetBtState *nb, int idx) {
    if (!nb || idx < 0 || idx >= nb->n_bt_devs) return;
    const BtDev *d = &nb->bt_devs[idx];
    AsyncTask *t = calloc(1, sizeof(*t));
    if (!t) return;
    t->nb = nb;
    t->kind = 3;
    t->flag = d->connected;
    snprintf(t->a, sizeof(t->a), "%.255s", d->obj_path);
    t->b[0] = d->paired ? 'C' : 'P';
    if (!d->paired) bt_agent_set_active(nb, true);
    pthread_mutex_lock(&nb->mu);
    snprintf(nb->bt_busy_addr, sizeof(nb->bt_busy_addr), "%.31s", d->addr);
    nb->bt_err[0] = '\0';
    pthread_mutex_unlock(&nb->mu);
    launch_task(t);
}

void bt_toggle_trust(NetBtState *nb, int idx) {
    if (!nb || idx < 0 || idx >= nb->n_bt_devs) return;
    bool next = !nb->bt_devs[idx].trusted;
    nb->bt_devs[idx].trusted = next;
    char *av[] = { "bluetoothctl", next ? "trust" : "untrust", nb->bt_devs[idx].addr, NULL };
    util_spawn_bg(av);
}

void bt_unpair(NetBtState *nb, int idx) {
    if (!nb || idx < 0 || idx >= nb->n_bt_devs) return;
    AsyncTask *t = calloc(1, sizeof(*t));
    if (!t) return;
    t->nb = nb;
    t->kind = 4;
    snprintf(t->a, sizeof(t->a), "%.31s", nb->bt_devs[idx].addr);
    launch_task(t);
}

bool bt_save_lhdc_conf(NetBtState *nb, int lhdc_quality, bool avrcp_hw_vol) {
    if (!nb) return false;
    static const char *QUALS[4] = { "auto", "high", "mid", "low" };
    if (lhdc_quality < 0 || lhdc_quality > 3) lhdc_quality = 0;
    nb->lhdc_quality = lhdc_quality;
    nb->avrcp_hw_vol = avrcp_hw_vol;

    char path[PATH_MAX], dir[PATH_MAX];
    util_cfg_path(path, sizeof(path), "wireplumber/wireplumber.conf.d/51-bluez-lhdc.conf");
    snprintf(dir, sizeof(dir), "%s", path);
    char *sl = strrchr(dir, '/');
    if (sl) { *sl = '\0'; mkdir(dir, 0755); }

    char buf[1024];
    int n = snprintf(buf, sizeof(buf),
        "# Bluetooth A2DP tuning (managed by wlset):\n"
        "monitor.bluez.properties = {\n"
        "  bluez5.enable-hw-volume = %s\n"
        "}\n\n"
        "monitor.bluez.rules = [\n"
        "  {\n"
        "    matches = [\n"
        "      { device.name = \"~bluez_card.*\" }\n"
        "    ]\n"
        "    actions = {\n"
        "      update-props = {\n"
        "        bluez5.a2dp.lhdc.quality = \"%s\"\n"
        "%s"
        "      }\n"
        "    }\n"
        "  }\n"
        "]\n",
        avrcp_hw_vol ? "true" : "false",
        QUALS[lhdc_quality],
        avrcp_hw_vol ? "" : "        bluez5.hw-volume = []\n");
    if (n <= 0 || (size_t)n >= sizeof(buf)) return false;
    if (!util_write_atomic(path, buf, (size_t)n)) return false;

    if (!getenv("WLSET_NO_RELOAD")) {
        char *av[] = { "systemctl", "--user", "restart", "wireplumber.service", NULL };
        util_spawn_bg(av);
    }
    return true;
}
