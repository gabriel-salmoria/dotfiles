#define _GNU_SOURCE
#include "sys.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <libudev.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <math.h>
#include <net/if.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define WG_PROFILES_TSV "/var/lib/wg-switch/profiles.tsv"

struct SysMon {
    sd_bus *sys_bus;
    sd_bus *sess_bus; /* borrowed from main */
    sd_bus_slot *iwd_slot;
    sd_bus_slot *bt_prop_slot;
    sd_bus_slot *bt_om_slot;
    sd_bus_slot *bt_owner_slot;
    sd_bus_slot *mako_slot;
    bool iwd_need_refresh;
    bool bt_need_refresh;

    struct udev *udev;
    struct udev_monitor *udev_mon;
    int udev_fd;
    int nl_fd;
    int clock_fd;

    char bl_dir[PATH_MAX];
    char bat_dir[PATH_MAX];
    char ac_dir[PATH_MAX];

    /* Cached bar state */
    char clock_str[64];
    bool has_backlight;
    int backlight_pct;
    bool has_battery;
    int bat_pct;
    BatStatus bat_status;
    PowerProfile power_profile;

    bool wifi_connected;
    char wifi_ssid[64];
    bool eth_connected;
    char eth_if[32];

    bool vpn_connected;
    char vpn_cc[16];

    BtKind bt_kind;
    char bt_alias[64];
    int bt_battery;

    bool recording;
    bool dnd;
    bool phone_connected;
    int phone_battery;
    bool phone_usb;
    bool dirty_from_cb;
};

/* ---------- Small File & Pure Helpers ---------- */

static bool read_line_file(const char *path, char *out, size_t out_sz) {
    if (!path || !out || out_sz == 0) return false;
    out[0] = '\0';
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = (fgets(out, (int)out_sz, f) != NULL);
    fclose(f);
    if (!ok) return false;
    size_t n = strlen(out);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) {
        out[--n] = '\0';
    }
    return true;
}

static bool read_int_file(const char *path, long *out) {
    char buf[64];
    if (!read_line_file(path, buf, sizeof(buf)) || !buf[0]) return false;
    char *end = NULL;
    long v = strtol(buf, &end, 10);
    if (end == buf) return false;
    *out = v;
    return true;
}

PowerProfile sys_classify_power_profile(const char *governor, const char *epp) {
    if (governor && strcmp(governor, "performance") == 0) return PROF_GAMEMODE;
    if (epp) {
        if (strcmp(epp, "performance") == 0) return PROF_PERF;
        if (strcmp(epp, "power") == 0 || strcmp(epp, "balance_power") == 0) return PROF_SAVER;
    }
    return PROF_BALANCED;
}

bool sys_lookup_vpn_cc(const char *tsv_path, const char *iface, char *out_cc, size_t out_sz) {
    if (!out_cc || out_sz == 0) return false;
    out_cc[0] = '\0';
    if (!iface || !*iface) return false;

    if (tsv_path && *tsv_path) {
        FILE *f = fopen(tsv_path, "r");
        if (f) {
            char line[512];
            while (fgets(line, sizeof(line), f)) {
                char *t1 = strchr(line, '\t');
                if (!t1) continue;
                *t1 = '\0';
                if (strcmp(line, iface) != 0) continue;
                char *cc = t1 + 1;
                char *t2 = strchr(cc, '\t');
                if (t2) *t2 = '\0';
                size_t cl = strlen(cc);
                while (cl > 0 && (cc[cl - 1] == '\n' || cc[cl - 1] == '\r')) cc[--cl] = '\0';
                if (cl > 0) {
                    snprintf(out_cc, out_sz, "%s", cc);
                    fclose(f);
                    return true;
                }
            }
            fclose(f);
        }
    }

    /* Fallback matching wg-switch regex ^(wg-)?([A-Za-z]{2})($|[-_]) */
    const char *p = iface;
    if (strncmp(p, "wg-", 3) == 0) p += 3;
    if (isalpha((unsigned char)p[0]) && isalpha((unsigned char)p[1]) &&
        (p[2] == '\0' || p[2] == '-' || p[2] == '_')) {
        if (out_sz >= 3) {
            out_cc[0] = (char)toupper((unsigned char)p[0]);
            out_cc[1] = (char)toupper((unsigned char)p[1]);
            out_cc[2] = '\0';
            return true;
        }
    }
    snprintf(out_cc, out_sz, "ON");
    return true;
}

/* ---------- Clock (Minute-Aligned timerfd) ---------- */

static void arm_clock_timer(SysMon *s) {
    if (s->clock_fd < 0) return;
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    time_t next_min = (now.tv_sec / 60 + 1) * 60;
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    its.it_value.tv_sec = next_min;
    its.it_value.tv_nsec = 5000000L; /* +5ms guard past boundary */
    timerfd_settime(s->clock_fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &its, NULL);
}

static bool update_clock(SysMon *s) {
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char buf[64] = {0};
    strftime(buf, sizeof(buf), "%a %d %b  %H:%M", &tm_now);
    bool changed = (strcmp(buf, s->clock_str) != 0);
    snprintf(s->clock_str, sizeof(s->clock_str), "%s", buf);
    arm_clock_timer(s);
    return changed;
}

/* ---------- Backlight, Battery & Power Profile ---------- */

static void discover_sysfs(SysMon *s) {
    s->bl_dir[0] = '\0';
    DIR *d = opendir("/sys/class/backlight");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.' || de->d_name[0] == '\0') continue;
            bool is_amd = (strncmp(de->d_name, "amdgpu", 6) == 0);
            bool is_intel = (strncmp(de->d_name, "intel", 5) == 0);
            if (!s->bl_dir[0] || is_amd || is_intel) {
                snprintf(s->bl_dir, sizeof(s->bl_dir), "/sys/class/backlight/%s", de->d_name);
                if (is_amd) break;
            }
        }
        closedir(d);
    }

    s->bat_dir[0] = '\0';
    s->ac_dir[0] = '\0';
    d = opendir("/sys/class/power_supply");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) {
            if (de->d_name[0] == '.') continue;
            char tp[PATH_MAX], typ[32];
            snprintf(tp, sizeof(tp), "/sys/class/power_supply/%.255s/type", de->d_name);
            if (!read_line_file(tp, typ, sizeof(typ))) continue;
            if (strcmp(typ, "Battery") == 0 && !s->bat_dir[0]) {
                snprintf(s->bat_dir, sizeof(s->bat_dir), "/sys/class/power_supply/%.255s", de->d_name);
            } else if (strcmp(typ, "Mains") == 0 && !s->ac_dir[0]) {
                snprintf(s->ac_dir, sizeof(s->ac_dir), "/sys/class/power_supply/%.255s", de->d_name);
            }
        }
        closedir(d);
    }
}

static bool refresh_backlight(SysMon *s) {
    if (!s->bl_dir[0]) {
        bool ch = s->has_backlight;
        s->has_backlight = false;
        return ch;
    }
    char pcur[PATH_MAX], pmax[PATH_MAX];
    snprintf(pcur, sizeof(pcur), "%.3900s/brightness", s->bl_dir);
    snprintf(pmax, sizeof(pmax), "%.3900s/max_brightness", s->bl_dir);
    long cur = 0, mx = 0;
    if (!read_int_file(pcur, &cur) || !read_int_file(pmax, &mx) || mx <= 0) return false;
    int pct = (int)lround((double)cur * 100.0 / (double)mx);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    bool ch = (!s->has_backlight || s->backlight_pct != pct);
    s->has_backlight = true;
    s->backlight_pct = pct;
    return ch;
}

static bool refresh_battery(SysMon *s) {
    if (!s->bat_dir[0]) {
        bool ch = s->has_battery;
        s->has_battery = false;
        return ch;
    }
    char pcap[PATH_MAX], pst[PATH_MAX], st_str[32] = {0};
    snprintf(pcap, sizeof(pcap), "%.3900s/capacity", s->bat_dir);
    snprintf(pst, sizeof(pst), "%.3900s/status", s->bat_dir);
    long cap = 0;
    if (!read_int_file(pcap, &cap)) return false;
    if (cap < 0) cap = 0;
    if (cap > 100) cap = 100;
    read_line_file(pst, st_str, sizeof(st_str));

    long ac_online = 0;
    if (s->ac_dir[0]) {
        char pac[PATH_MAX];
        snprintf(pac, sizeof(pac), "%.3900s/online", s->ac_dir);
        read_int_file(pac, &ac_online);
    }

    BatStatus bs = BAT_DISCHARGING;
    if (strcmp(st_str, "Charging") == 0) bs = BAT_CHARGING;
    else if (strcmp(st_str, "Full") == 0 || (strcmp(st_str, "Not charging") == 0 && ac_online == 1))
        bs = BAT_PLUGGED;

    bool ch = (!s->has_battery || s->bat_pct != (int)cap || s->bat_status != bs);
    s->has_battery = true;
    s->bat_pct = (int)cap;
    s->bat_status = bs;
    return ch;
}

bool sys_refresh_power_profile(SysMon *s) {
    if (!s) return false;
    char gov[64] = "powersave", epp[64] = "balance_performance";
    read_line_file("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor", gov, sizeof(gov));
    read_line_file("/sys/devices/system/cpu/cpufreq/policy0/energy_performance_preference", epp, sizeof(epp));
    PowerProfile prof = sys_classify_power_profile(gov, epp);
    bool ch = (prof != s->power_profile);
    s->power_profile = prof;
    return ch;
}

/* ---------- VPN & Ethernet via /sys/class/net + getifaddrs ---------- */

bool sys_refresh_vpn(SysMon *s) {
    if (!s) return false;
    bool found = false;
    char cc[16] = {0};

    DIR *d = opendir("/sys/class/net");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) {
            if (de->d_name[0] == '.') continue;
            char ue[PATH_MAX];
            snprintf(ue, sizeof(ue), "/sys/class/net/%.255s/uevent", de->d_name);
            FILE *f = fopen(ue, "r");
            if (!f) continue;
            char line[128];
            bool is_wg = false;
            while (fgets(line, sizeof(line), f)) {
                if (strncmp(line, "DEVTYPE=wireguard", 17) == 0 &&
                    (line[17] == '\n' || line[17] == '\0' || line[17] == '\r')) {
                    is_wg = true;
                    break;
                }
            }
            fclose(f);
            if (is_wg) {
                found = true;
                sys_lookup_vpn_cc(WG_PROFILES_TSV, de->d_name, cc, sizeof(cc));
                break;
            }
        }
        closedir(d);
    }

    bool ch = (found != s->vpn_connected || strcmp(cc, s->vpn_cc) != 0);
    s->vpn_connected = found;
    snprintf(s->vpn_cc, sizeof(s->vpn_cc), "%s", cc);
    return ch;
}

static bool is_wireless_iface(const char *ifname) {
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "/sys/class/net/%.64s/wireless", ifname);
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool is_wireguard_iface(const char *ifname) {
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "/sys/class/net/%.64s/uevent", ifname);
    FILE *f = fopen(p, "r");
    if (!f) return false;
    char line[128];
    bool wg = false;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "DEVTYPE=wireguard", 17) == 0) { wg = true; break; }
    }
    fclose(f);
    return wg;
}

static bool refresh_ethernet(SysMon *s) {
    bool found = false;
    char ifname[32] = {0};

    struct ifaddrs *ifas = NULL;
    if (getifaddrs(&ifas) == 0) {
        for (struct ifaddrs *ifa = ifas; ifa; ifa = ifa->ifa_next) {
            if (!ifa->ifa_name || !ifa->ifa_addr) continue;
            if (ifa->ifa_addr->sa_family != AF_INET) continue;
            if ((ifa->ifa_flags & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING)) continue;
            if (ifa->ifa_flags & IFF_LOOPBACK) continue;
            const char *n = ifa->ifa_name;
            if (strncmp(n, "docker", 6) == 0 || strncmp(n, "br-", 3) == 0 ||
                strncmp(n, "veth", 4) == 0 || strncmp(n, "virbr", 5) == 0 ||
                strncmp(n, "tailscale", 9) == 0) continue;
            if (is_wireless_iface(n) || is_wireguard_iface(n)) continue;
            found = true;
            snprintf(ifname, sizeof(ifname), "%.31s", n);
            break;
        }
        freeifaddrs(ifas);
    }

    bool ch = (found != s->eth_connected || strcmp(ifname, s->eth_if) != 0);
    s->eth_connected = found;
    snprintf(s->eth_if, sizeof(s->eth_if), "%s", ifname);
    return ch;
}

/* ---------- iwd Wi-Fi via System sd-bus ---------- */

static bool refresh_iwd(SysMon *s) {
    if (!s->sys_bus) return false;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *rep = NULL;
    int r = sd_bus_call_method(s->sys_bus, "net.connman.iwd", "/",
                               "org.freedesktop.DBus.ObjectManager",
                               "GetManagedObjects", &err, &rep, "");
    if (r < 0 || !rep) {
        sd_bus_error_free(&err);
        bool ch = s->wifi_connected;
        s->wifi_connected = false;
        s->wifi_ssid[0] = '\0';
        return ch;
    }

    char conn_net_path[256] = {0};
    typedef struct { char path[256]; char name[64]; } NetPair;
    NetPair nets[64];
    int nnets = 0;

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
                    if (iface && strcmp(iface, "net.connman.iwd.Station") == 0) {
                        char st[32] = {0}, cn[256] = {0};
                        if (sd_bus_message_enter_container(rep, 'a', "{sv}") >= 0) {
                            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                                const char *k = NULL;
                                sd_bus_message_read(rep, "s", &k);
                                if (k && strcmp(k, "State") == 0) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                                        if (sd_bus_message_read(rep, "s", &v) >= 0 && v)
                                            snprintf(st, sizeof(st), "%s", v);
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else if (k && strcmp(k, "ConnectedNetwork") == 0) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "o") >= 0) {
                                        if (sd_bus_message_read(rep, "o", &v) >= 0 && v)
                                            snprintf(cn, sizeof(cn), "%s", v);
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else {
                                    sd_bus_message_skip(rep, "v");
                                }
                                sd_bus_message_exit_container(rep);
                            }
                            sd_bus_message_exit_container(rep);
                        }
                        if (strcmp(st, "connected") == 0 && cn[0]) {
                            snprintf(conn_net_path, sizeof(conn_net_path), "%s", cn);
                        }
                    } else if (iface && strcmp(iface, "net.connman.iwd.Network") == 0 && nnets < 64) {
                        char nm[64] = {0};
                        if (sd_bus_message_enter_container(rep, 'a', "{sv}") >= 0) {
                            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                                const char *k = NULL;
                                sd_bus_message_read(rep, "s", &k);
                                if (k && strcmp(k, "Name") == 0) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                                        if (sd_bus_message_read(rep, "s", &v) >= 0 && v)
                                            snprintf(nm, sizeof(nm), "%s", v);
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else {
                                    sd_bus_message_skip(rep, "v");
                                }
                                sd_bus_message_exit_container(rep);
                            }
                            sd_bus_message_exit_container(rep);
                        }
                        if (obj && nm[0]) {
                            snprintf(nets[nnets].path, sizeof(nets[nnets].path), "%s", obj);
                            snprintf(nets[nnets].name, sizeof(nets[nnets].name), "%s", nm);
                            nnets++;
                        }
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
    sd_bus_error_free(&err);

    bool conn = false;
    char ssid[64] = {0};
    if (conn_net_path[0]) {
        for (int i = 0; i < nnets; i++) {
            if (strcmp(nets[i].path, conn_net_path) == 0) {
                conn = true;
                snprintf(ssid, sizeof(ssid), "%s", nets[i].name);
                break;
            }
        }
    }

    bool ch = (conn != s->wifi_connected || strcmp(ssid, s->wifi_ssid) != 0);
    s->wifi_connected = conn;
    snprintf(s->wifi_ssid, sizeof(s->wifi_ssid), "%s", ssid);
    return ch;
}

/* ---------- BlueZ Bluetooth via System sd-bus ---------- */

static bool refresh_bluez(SysMon *s) {
    if (!s->sys_bus) return false;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *rep = NULL;
    int r = sd_bus_call_method(s->sys_bus, "org.bluez", "/",
                               "org.freedesktop.DBus.ObjectManager",
                               "GetManagedObjects", &err, &rep, "");
    if (r < 0 || !rep) {
        sd_bus_error_free(&err);
        bool ch = (s->bt_kind != BT_OFF);
        s->bt_kind = BT_OFF;
        s->bt_alias[0] = '\0';
        s->bt_battery = -1;
        return ch;
    }

    bool any_powered = false;
    bool dev_conn = false;
    char best_alias[64] = {0};
    int best_bat = -1;

    if (sd_bus_message_enter_container(rep, 'a', "{oa{sa{sv}}}") >= 0) {
        while (sd_bus_message_enter_container(rep, 'e', "oa{sa{sv}}") > 0) {
            const char *obj = NULL;
            sd_bus_message_read(rep, "o", &obj);
            (void)obj;

            bool is_dev_connected = false;
            char dev_alias[64] = {0};
            int dev_bat = -1;

            if (sd_bus_message_enter_container(rep, 'a', "{sa{sv}}") >= 0) {
                while (sd_bus_message_enter_container(rep, 'e', "sa{sv}") > 0) {
                    const char *iface = NULL;
                    sd_bus_message_read(rep, "s", &iface);
                    if (iface && strcmp(iface, "org.bluez.Adapter1") == 0) {
                        if (sd_bus_message_enter_container(rep, 'a', "{sv}") >= 0) {
                            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                                const char *k = NULL;
                                sd_bus_message_read(rep, "s", &k);
                                if (k && strcmp(k, "Powered") == 0) {
                                    int v = 0;
                                    if (sd_bus_message_enter_container(rep, 'v', "b") >= 0) {
                                        if (sd_bus_message_read(rep, "b", &v) >= 0 && v) any_powered = true;
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else {
                                    sd_bus_message_skip(rep, "v");
                                }
                                sd_bus_message_exit_container(rep);
                            }
                            sd_bus_message_exit_container(rep);
                        }
                    } else if (iface && strcmp(iface, "org.bluez.Device1") == 0) {
                        if (sd_bus_message_enter_container(rep, 'a', "{sv}") >= 0) {
                            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                                const char *k = NULL;
                                sd_bus_message_read(rep, "s", &k);
                                if (k && strcmp(k, "Connected") == 0) {
                                    int v = 0;
                                    if (sd_bus_message_enter_container(rep, 'v', "b") >= 0) {
                                        if (sd_bus_message_read(rep, "b", &v) >= 0 && v) is_dev_connected = true;
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else if (k && (strcmp(k, "Alias") == 0 || (strcmp(k, "Name") == 0 && !dev_alias[0]))) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                                        if (sd_bus_message_read(rep, "s", &v) >= 0 && v)
                                            snprintf(dev_alias, sizeof(dev_alias), "%s", v);
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else {
                                    sd_bus_message_skip(rep, "v");
                                }
                                sd_bus_message_exit_container(rep);
                            }
                            sd_bus_message_exit_container(rep);
                        }
                    } else if (iface && strcmp(iface, "org.bluez.Battery1") == 0) {
                        if (sd_bus_message_enter_container(rep, 'a', "{sv}") >= 0) {
                            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                                const char *k = NULL;
                                sd_bus_message_read(rep, "s", &k);
                                if (k && strcmp(k, "Percentage") == 0) {
                                    uint8_t v = 0;
                                    if (sd_bus_message_enter_container(rep, 'v', "y") >= 0) {
                                        if (sd_bus_message_read(rep, "y", &v) >= 0) dev_bat = (int)v;
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else {
                                    sd_bus_message_skip(rep, "v");
                                }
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

            if (is_dev_connected && (!dev_conn || (best_bat < 0 && dev_bat >= 0))) {
                dev_conn = true;
                snprintf(best_alias, sizeof(best_alias), "%s", dev_alias);
                best_bat = dev_bat;
            }
            sd_bus_message_exit_container(rep);
        }
        sd_bus_message_exit_container(rep);
    }

    sd_bus_message_unref(rep);
    sd_bus_error_free(&err);

    BtKind nk = !any_powered ? BT_OFF : (dev_conn ? BT_CONNECTED : BT_ON);
    bool ch = (nk != s->bt_kind || strcmp(best_alias, s->bt_alias) != 0 || best_bat != s->bt_battery);
    s->bt_kind = nk;
    snprintf(s->bt_alias, sizeof(s->bt_alias), "%s", best_alias);
    s->bt_battery = best_bat;
    return ch;
}

/* ---------- Status: wf-recorder (/proc) + Mako DND (session sd-bus) ---------- */

static pid_t find_proc_by_comm(const char *target) {
    DIR *d = opendir("/proc");
    if (!d) return -1;
    struct dirent *de;
    pid_t found = -1;
    while ((de = readdir(d))) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        char p[64], comm[64];
        snprintf(p, sizeof(p), "/proc/%.16s/comm", de->d_name);
        if (read_line_file(p, comm, sizeof(comm)) && strcmp(comm, target) == 0) {
            found = (pid_t)strtol(de->d_name, NULL, 10);
            break;
        }
    }
    closedir(d);
    return found;
}

static bool query_notify_dnd(SysMon *s) {
    if (!s->sess_bus) return false;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *rep = NULL;
    int r = sd_bus_call_method(s->sess_bus, "org.voidrose.Notify",
                               "/org/voidrose/Notify", "org.voidrose.Notify",
                               "GetDnd", &err, &rep, "");
    bool dnd = false;
    if (r >= 0 && rep) {
        int on = 0;
        if (sd_bus_message_read(rep, "b", &on) >= 0) dnd = (on != 0);
    }
    sd_bus_message_unref(rep);
    sd_bus_error_free(&err);
    return dnd;
}

bool sys_refresh_status(SysMon *s) {
    if (!s) return false;
    bool rec = (find_proc_by_comm("wf-recorder") > 0);
    bool dnd = query_notify_dnd(s);
    bool ch = (rec != s->recording || dnd != s->dnd);
    s->recording = rec;
    s->dnd = dnd;
    return ch;
}

bool sys_click_status(SysMon *s) {
    if (!s) return false;
    if (s->recording) {
        pid_t pid = find_proc_by_comm("wf-recorder");
        if (pid > 0) kill(pid, SIGINT);
        usleep(80000);
        return sys_refresh_status(s);
    }
    if (s->dnd && s->sess_bus) {
        sd_bus_error err = SD_BUS_ERROR_NULL;
        sd_bus_call_method(s->sess_bus, "org.voidrose.Notify",
                           "/org/voidrose/Notify", "org.voidrose.Notify",
                           "SetDnd", &err, NULL, "b", 0);
        sd_bus_error_free(&err);
        return sys_refresh_status(s);
    }
    return false;
}

/* ---------- sd-bus Signal Callbacks ---------- */

static int on_iwd_signal(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)m; (void)err;
    SysMon *s = ud;
    s->iwd_need_refresh = true;
    return 0;
}

static bool bt_signal_is_relevant(sd_bus_message *m) {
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

    /* Ignore RSSI/discovery noise; only refresh on connection/identity state changes */
    bool relevant = false;
    if (sd_bus_message_enter_container(m, 'a', "{sv}") >= 0) {
        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
            const char *k = NULL;
            if (sd_bus_message_read(m, "s", &k) >= 0 && k) {
                if (strcmp(k, "Connected") == 0 ||
                    strcmp(k, "Alias") == 0 ||
                    strcmp(k, "Name") == 0 ||
                    strcmp(k, "Paired") == 0) {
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

static int on_bt_signal(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    SysMon *s = ud;
    if (bt_signal_is_relevant(m)) s->bt_need_refresh = true;
    return 0;
}

static int on_notify_signal(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    SysMon *s = ud;
    int on = 0;
    if (m && sd_bus_message_read(m, "b", &on) >= 0) {
        bool dnd = (on != 0);
        if (dnd != s->dnd) {
            s->dnd = dnd;
            s->dirty_from_cb = true;
        }
        return 0;
    }
    if (sys_refresh_status(s)) s->dirty_from_cb = true;
    return 0;
}

/* ---------- Lifecycle & Poll Dispatch ---------- */

SysMon *sys_create(sd_bus *sess_bus) {
    SysMon *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->sess_bus = sess_bus;
    s->udev_fd = -1;
    s->nl_fd = -1;
    s->clock_fd = -1;
    s->bt_battery = -1;
    s->phone_battery = -1;

    discover_sysfs(s);

    /* Clock timerfd */
    s->clock_fd = timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK | TFD_CLOEXEC);
    update_clock(s);

    /* udev monitor for backlight & power_supply */
    s->udev = udev_new();
    if (s->udev) {
        s->udev_mon = udev_monitor_new_from_netlink(s->udev, "udev");
        if (s->udev_mon) {
            udev_monitor_filter_add_match_subsystem_devtype(s->udev_mon, "backlight", NULL);
            udev_monitor_filter_add_match_subsystem_devtype(s->udev_mon, "power_supply", NULL);
            if (udev_monitor_enable_receiving(s->udev_mon) == 0) {
                s->udev_fd = udev_monitor_get_fd(s->udev_mon);
                int fl = fcntl(s->udev_fd, F_GETFL, 0);
                if (fl >= 0) fcntl(s->udev_fd, F_SETFL, fl | O_NONBLOCK);
            }
        }
    }

    /* NETLINK_ROUTE for Ethernet carrier/IP + WireGuard interface add/remove */
    s->nl_fd = socket(AF_NETLINK, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_ROUTE);
    if (s->nl_fd >= 0) {
        struct sockaddr_nl nl;
        memset(&nl, 0, sizeof(nl));
        nl.nl_family = AF_NETLINK;
        nl.nl_groups = RTMGRP_LINK | RTMGRP_IPV4_IFADDR;
        if (bind(s->nl_fd, (struct sockaddr *)&nl, sizeof(nl)) < 0) {
            close(s->nl_fd);
            s->nl_fd = -1;
        }
    }

    /* System sd-bus for iwd + BlueZ (capped RPC timeout so daemon hiccups never freeze bar) */
    if (sd_bus_open_system(&s->sys_bus) >= 0 && s->sys_bus) {
        sd_bus_set_method_call_timeout(s->sys_bus, 1500000ULL);
        sd_bus_add_match(s->sys_bus, &s->iwd_slot,
                         "type='signal',sender='net.connman.iwd'", on_iwd_signal, s);
        sd_bus_add_match(s->sys_bus, &s->bt_prop_slot,
                         "type='signal',sender='org.bluez',"
                         "interface='org.freedesktop.DBus.Properties',"
                         "member='PropertiesChanged'", on_bt_signal, s);
        sd_bus_add_match(s->sys_bus, &s->bt_om_slot,
                         "type='signal',sender='org.bluez',"
                         "interface='org.freedesktop.DBus.ObjectManager'", on_bt_signal, s);
        sd_bus_add_match(s->sys_bus, &s->bt_owner_slot,
                         "type='signal',sender='org.freedesktop.DBus',"
                         "interface='org.freedesktop.DBus',"
                         "member='NameOwnerChanged',arg0='org.bluez'", on_bt_signal, s);
    }

    /* Session sd-bus match for wlnotify DND changes */
    if (s->sess_bus) {
        sd_bus_add_match(s->sess_bus, &s->mako_slot,
                         "type='signal',sender='org.voidrose.Notify',"
                         "path='/org/voidrose/Notify',"
                         "interface='org.voidrose.Notify',"
                         "member='DndChanged'",
                         on_notify_signal, s);
    }

    /* Initial state snapshot */
    refresh_backlight(s);
    refresh_battery(s);
    sys_refresh_power_profile(s);
    refresh_ethernet(s);
    sys_refresh_vpn(s);
    refresh_iwd(s);
    refresh_bluez(s);
    sys_refresh_status(s);
    sys_refresh_phone(s);

    /* Drain any NameAcquired / queued signals pulled into rqueue by initial sync calls */
    if (s->sys_bus) {
        while (sd_bus_process(s->sys_bus, NULL) > 0) {}
        s->bt_need_refresh = false;
        s->iwd_need_refresh = false;
    }
    return s;
}

void sys_destroy(SysMon *s) {
    if (!s) return;
    if (s->mako_slot)     sd_bus_slot_unref(s->mako_slot);
    if (s->iwd_slot)      sd_bus_slot_unref(s->iwd_slot);
    if (s->bt_prop_slot)  sd_bus_slot_unref(s->bt_prop_slot);
    if (s->bt_om_slot)    sd_bus_slot_unref(s->bt_om_slot);
    if (s->bt_owner_slot) sd_bus_slot_unref(s->bt_owner_slot);
    if (s->sys_bus)       sd_bus_unref(s->sys_bus);
    if (s->udev_mon)  udev_monitor_unref(s->udev_mon);
    if (s->udev)      udev_unref(s->udev);
    if (s->nl_fd >= 0)    close(s->nl_fd);
    if (s->clock_fd >= 0) close(s->clock_fd);
    free(s);
}

int sys_get_sysbus_fd(const SysMon *s)  { return (s && s->sys_bus) ? sd_bus_get_fd(s->sys_bus) : -1; }
int sys_get_udev_fd(const SysMon *s)    { return s ? s->udev_fd : -1; }
int sys_get_netlink_fd(const SysMon *s) { return s ? s->nl_fd : -1; }
int sys_get_clock_fd(const SysMon *s)   { return s ? s->clock_fd : -1; }

bool sys_on_sysbus(SysMon *s) {
    if (!s || !s->sys_bus) return false;
    s->dirty_from_cb = false;
    /* Coalesce signal bursts into a single RPC per pass; never re-enter inside callback */
    for (int pass = 0; pass < 3; pass++) {
        s->bt_need_refresh = false;
        s->iwd_need_refresh = false;
        while (sd_bus_process(s->sys_bus, NULL) > 0) {}
        if (!s->bt_need_refresh && !s->iwd_need_refresh) break;
        if (s->bt_need_refresh && refresh_bluez(s)) s->dirty_from_cb = true;
        if (s->iwd_need_refresh && refresh_iwd(s)) s->dirty_from_cb = true;
    }
    /* Leave sd_bus rqueue completely empty before returning to poll() */
    while (sd_bus_process(s->sys_bus, NULL) > 0) {}
    return s->dirty_from_cb;
}

bool sys_consume_dirty(SysMon *s) {
    if (!s) return false;
    bool d = s->dirty_from_cb;
    s->dirty_from_cb = false;
    return d;
}

bool sys_on_udev(SysMon *s) {
    if (!s || !s->udev_mon) return false;
    bool ch = false;
    struct udev_device *dev;
    bool bl = false, ps = false;
    while ((dev = udev_monitor_receive_device(s->udev_mon)) != NULL) {
        const char *sub = udev_device_get_subsystem(dev);
        if (sub && strcmp(sub, "backlight") == 0) bl = true;
        else if (sub && strcmp(sub, "power_supply") == 0) ps = true;
        udev_device_unref(dev);
    }
    if (bl) ch |= refresh_backlight(s);
    if (ps) {
        ch |= refresh_battery(s);
        ch |= sys_refresh_power_profile(s);
    }
    return ch;
}

bool sys_on_netlink(SysMon *s) {
    if (!s || s->nl_fd < 0) return false;
    char buf[4096];
    while (recv(s->nl_fd, buf, sizeof(buf), MSG_DONTWAIT) > 0) {}
    bool ch = false;
    ch |= refresh_ethernet(s);
    ch |= sys_refresh_vpn(s);
    return ch;
}

bool sys_on_clock(SysMon *s) {
    if (!s || s->clock_fd < 0) return false;
    uint64_t exp = 0;
    ssize_t r = read(s->clock_fd, &exp, sizeof(exp));
    (void)r;
    return update_clock(s);
}

bool sys_refresh_phone(SysMon *s) {
    if (!s) return false;
    bool conn = false;
    int bat = -1;
    bool is_usb = false;

    const char *rt = getenv("XDG_RUNTIME_DIR");
    char path[108];
    if (rt && rt[0]) snprintf(path, sizeof(path), "%.90s/wllink.sock", rt);
    else snprintf(path, sizeof(path), "/tmp/wllink-%u.sock", (unsigned)getuid());

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd >= 0) {
        struct timeval tv = { .tv_sec = 0, .tv_usec = 50000 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        struct sockaddr_un sun = {0};
        sun.sun_family = AF_UNIX;
        snprintf(sun.sun_path, sizeof(sun.sun_path), "%s", path);
        if (connect(fd, (struct sockaddr *)&sun, sizeof(sun)) == 0) {
            if (send(fd, "STATUS\n", 7, MSG_NOSIGNAL) == 7) {
                char buf[1024];
                ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
                if (n > 0) {
                    buf[n] = '\0';
                    char *p = buf;
                    while (p && *p) {
                        char *nl = strchr(p, '\n');
                        if (nl) *nl = '\0';
                        if (strcmp(p, "connected=1") == 0) conn = true;
                        else if (strncmp(p, "battery=", 8) == 0) bat = atoi(p + 8);
                        else if (strcmp(p, "transport=usb") == 0) is_usb = true;
                        p = nl ? nl + 1 : NULL;
                    }
                }
            }
        }
        close(fd);
    }

    bool ch = (conn != s->phone_connected || bat != s->phone_battery || is_usb != s->phone_usb);
    s->phone_connected = conn;
    s->phone_battery = bat;
    s->phone_usb = is_usb;
    return ch;
}

void sys_fill_snap(const SysMon *s, BarSnap *snap) {
    if (!s || !snap) return;
    snprintf(snap->clock_str, sizeof(snap->clock_str), "%s", s->clock_str);
    snap->has_backlight = s->has_backlight;
    snap->backlight_pct = s->backlight_pct;
    snap->has_battery = s->has_battery;
    snap->bat_pct = s->bat_pct;
    snap->bat_status = s->bat_status;
    snap->power_profile = s->power_profile;

    if (s->wifi_connected && s->wifi_ssid[0]) {
        snap->net_kind = NET_WIFI;
        snprintf(snap->net_label, sizeof(snap->net_label), "%s", s->wifi_ssid);
    } else if (s->eth_connected && s->eth_if[0]) {
        snap->net_kind = NET_ETH;
        snprintf(snap->net_label, sizeof(snap->net_label), "%s", s->eth_if);
    } else {
        snap->net_kind = NET_OFF;
        snap->net_label[0] = '\0';
    }

    snap->vpn_connected = s->vpn_connected;
    snprintf(snap->vpn_cc, sizeof(snap->vpn_cc), "%s", s->vpn_cc);

    snap->bt_kind = s->bt_kind;
    snprintf(snap->bt_alias, sizeof(snap->bt_alias), "%s", s->bt_alias);
    snap->bt_battery = s->bt_battery;

    snap->recording = s->recording;
    snap->dnd = s->dnd;
    snap->phone_connected = s->phone_connected;
    snap->phone_battery = s->phone_battery;
    snap->phone_usb = s->phone_usb;
}
