#define _GNU_SOURCE
#include "sys_sync.h"
#include "util.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <libudev.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

#define WG_PROFILES_TSV "/var/lib/wg-switch/profiles.tsv"

struct SysSync {
    SysSnapshot snap;

    char bl_dir[PATH_MAX];
    char bat_dir[PATH_MAX];
    char ac_dir[PATH_MAX];

    struct udev *udev;
    struct udev_monitor *udev_mon;
    int udev_fd;

    sd_bus *sys_bus;
    sd_bus *sess_bus;
    sd_bus_slot *iwd_slot;
    sd_bus_slot *bt_prop_slot;
    sd_bus_slot *bt_om_slot;
    sd_bus_slot *dnd_slot;
    sd_bus_slot *notif_closed_slot;
    bool iwd_dirty;
    bool bt_dirty;
    bool sess_dirty;
    bool notif_dirty;
    char wifi_dev[32];

    int inotify_fd;
    int wd_widgets;
    int wd_state;
    int wd_swayidle;
    int wd_mango;
    int wd_wllink;

    int sig_fd;
};

static bool read_line(const char *path, char *buf, size_t sz) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fgets(buf, (int)sz, f) != NULL;
    fclose(f);
    if (!ok) return false;
    size_t l = strlen(buf);
    while (l > 0 && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = '\0';
    return true;
}

static void signal_wlbar(int rt_offset) {
    char sig[24];
    snprintf(sig, sizeof(sig), "-RTMIN+%d", rt_offset);
    char *av[] = { "pkill", "-x", sig, "wlbar", NULL };
    util_spawn_bg(av);
}

static void detect_wifi_dev(SysSync *s) {
    snprintf(s->wifi_dev, sizeof(s->wifi_dev), "wlan0");
    DIR *d = opendir("/sys/class/net");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char p[PATH_MAX];
        snprintf(p, sizeof(p), "/sys/class/net/%.255s/wireless", de->d_name);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(s->wifi_dev, sizeof(s->wifi_dev), "%.31s", de->d_name);
            break;
        }
    }
    closedir(d);
}

static void discover_sysfs(SysSync *s) {
    DIR *d = opendir("/sys/class/backlight");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.') continue;
            snprintf(s->bl_dir, sizeof(s->bl_dir), "/sys/class/backlight/%s", de->d_name);
            s->snap.has_backlight = true;
            break;
        }
        closedir(d);
    }
    d = opendir("/sys/class/power_supply");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.') continue;
            char tp[PATH_MAX], ty[64];
            snprintf(tp, sizeof(tp), "/sys/class/power_supply/%s/type", de->d_name);
            if (!read_line(tp, ty, sizeof(ty))) continue;
            if (strcmp(ty, "Battery") == 0 && !s->bat_dir[0]) {
                snprintf(s->bat_dir, sizeof(s->bat_dir), "/sys/class/power_supply/%s", de->d_name);
                s->snap.has_battery = true;
            } else if (strcmp(ty, "Mains") == 0 && !s->ac_dir[0]) {
                snprintf(s->ac_dir, sizeof(s->ac_dir), "/sys/class/power_supply/%s", de->d_name);
            }
        }
        closedir(d);
    }
}

static bool refresh_brightness(SysSync *s) {
    if (!s->bl_dir[0]) return false;
    char p1[PATH_MAX], p2[PATH_MAX], b1[64], b2[64];
    snprintf(p1, sizeof(p1), "%.3900s/brightness", s->bl_dir);
    snprintf(p2, sizeof(p2), "%.3900s/max_brightness", s->bl_dir);
    if (!read_line(p1, b1, sizeof(b1)) || !read_line(p2, b2, sizeof(b2))) return false;
    double cur = atof(b1), mx = atof(b2);
    if (mx <= 0.0) return false;
    int pct = (int)lround(cur * 100.0 / mx);
    if (pct < 1) pct = 1;
    if (pct > 100) pct = 100;
    bool ch = (pct != s->snap.brightness_pct);
    s->snap.brightness_pct = pct;
    return ch;
}

static bool refresh_battery(SysSync *s) {
    if (!s->bat_dir[0]) return false;
    char p[PATH_MAX], b[64];
    int old_pct = s->snap.bat_pct;
    bool old_ac = s->snap.ac_online;

    if (s->ac_dir[0]) {
        snprintf(p, sizeof(p), "%.3900s/online", s->ac_dir);
        if (read_line(p, b, sizeof(b))) s->snap.ac_online = (atoi(b) != 0);
    }
    snprintf(p, sizeof(p), "%.3900s/capacity", s->bat_dir);
    if (read_line(p, b, sizeof(b))) s->snap.bat_pct = atoi(b);
    snprintf(p, sizeof(p), "%.3900s/status", s->bat_dir);
    if (read_line(p, b, sizeof(b))) snprintf(s->snap.bat_status, sizeof(s->snap.bat_status), "%.31s", b);

    double watts = 0.0;
    snprintf(p, sizeof(p), "%.3900s/power_now", s->bat_dir);
    if (read_line(p, b, sizeof(b))) {
        watts = fabs(atof(b)) / 1e6;
    } else {
        char c_s[64], v_s[64];
        snprintf(p, sizeof(p), "%.3900s/current_now", s->bat_dir);
        bool hc = read_line(p, c_s, sizeof(c_s));
        snprintf(p, sizeof(p), "%.3900s/voltage_now", s->bat_dir);
        bool hv = read_line(p, v_s, sizeof(v_s));
        if (hc && hv) watts = fabs(atof(c_s) * atof(v_s)) / 1e12;
    }
    s->snap.bat_watts = watts;

    snprintf(p, sizeof(p), "%.3900s/cycle_count", s->bat_dir);
    if (read_line(p, b, sizeof(b))) s->snap.bat_cycles = atoi(b);

    char cf[64], cd[64];
    snprintf(p, sizeof(p), "%.3900s/charge_full", s->bat_dir);
    bool hf = read_line(p, cf, sizeof(cf));
    snprintf(p, sizeof(p), "%.3900s/charge_full_design", s->bat_dir);
    bool hd = read_line(p, cd, sizeof(cd));
    if (hf && hd && atof(cd) > 0.0) {
        s->snap.bat_health_pct = (int)lround(atof(cf) * 100.0 / atof(cd));
    }

    return (s->snap.bat_pct != old_pct || s->snap.ac_online != old_ac);
}

static bool refresh_power_profile(SysSync *s) {
    char gov[64] = "powersave", epp[64] = "balance_performance";
    read_line("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor", gov, sizeof(gov));
    read_line("/sys/devices/system/cpu/cpufreq/policy0/energy_performance_preference", epp, sizeof(epp));
    bool gm = (strcmp(gov, "performance") == 0);
    PowerProfSel pf = PROF_BALANCED;
    if (gm || strcmp(epp, "performance") == 0) pf = PROF_PERF;
    else if (strcmp(epp, "power") == 0 || strcmp(epp, "balance_power") == 0) pf = PROF_SAVER;
    else pf = PROF_BALANCED;

    bool ch = (pf != s->snap.power_prof || gm != s->snap.gamemode_active);
    s->snap.power_prof = pf;
    s->snap.gamemode_active = gm;
    return ch;
}

static bool swayidle_running(void) {
    DIR *d = opendir("/proc");
    if (!d) return false;
    bool found = false;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        char p[320], comm[64];
        snprintf(p, sizeof(p), "/proc/%.255s/comm", de->d_name);
        if (read_line(p, comm, sizeof(comm)) && strcmp(comm, "swayidle") == 0) {
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

static void swayidle_path(char *out, size_t sz) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && xdg[0]) snprintf(out, sz, "%s/swayidle/config", xdg);
    else snprintf(out, sz, "%s/.config/swayidle/config", home ? home : "/tmp");
}

static bool refresh_idle(SysSync *s) {
    bool ka = !swayidle_running();
    int dim_sec = 0, lock_sec = 0;
    char path[PATH_MAX];
    swayidle_path(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (f) {
        char line[512];
        while (fgets(line, sizeof(line), f)) {
            char *p = line;
            while (*p && isspace((unsigned char)*p)) p++;
            if (strncmp(p, "timeout", 7) != 0 || !isspace((unsigned char)p[7])) continue;
            int sec = atoi(p + 8);
            if (strstr(p, "brightnessctl") && dim_sec == 0) dim_sec = sec;
            else if ((strstr(p, "lockwl") || strstr(p, "swaylock")) && lock_sec == 0) lock_sec = sec;
        }
        fclose(f);
    }
    int dp = (dim_sec <= 0) ? 3 : (dim_sec <= 90 ? 0 : (dim_sec <= 240 ? 1 : 2));
    int lp = (lock_sec <= 0) ? 3 : (lock_sec <= 180 ? 0 : (lock_sec <= 420 ? 1 : 2));
    bool ch = (ka != s->snap.keep_awake || dp != s->snap.dim_preset || lp != s->snap.lock_preset);
    s->snap.keep_awake = ka;
    s->snap.dim_preset = dp;
    s->snap.lock_preset = lp;
    return ch;
}

static bool lookup_vpn_cc(const char *iface, char *out, size_t sz) {
    snprintf(out, sz, "%.15s", iface);
    FILE *f = fopen(WG_PROFILES_TSV, "r");
    if (!f) return false;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *t1 = strchr(line, '\t');
        if (!t1) continue;
        *t1 = '\0';
        if (strcmp(line, iface) == 0) {
            char *cc = t1 + 1;
            char *t2 = strpbrk(cc, "\t\r\n");
            if (t2) *t2 = '\0';
            if (*cc) snprintf(out, sz, "%s", cc);
            fclose(f);
            return true;
        }
    }
    fclose(f);
    return false;
}

static bool refresh_vpn(SysSync *s) {
    bool found = false;
    char cc[16] = {0}, iface[32] = {0};
    DIR *d = opendir("/sys/class/net");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.') continue;
            char p[PATH_MAX], ty[32];
            snprintf(p, sizeof(p), "/sys/class/net/%s/type", de->d_name);
            if (read_line(p, ty, sizeof(ty)) && strcmp(ty, "65534") == 0) {
                found = true;
                snprintf(iface, sizeof(iface), "%.31s", de->d_name);
                lookup_vpn_cc(de->d_name, cc, sizeof(cc));
                break;
            }
        }
        closedir(d);
    }
    bool ch = (found != s->snap.vpn_connected || strcmp(cc, s->snap.vpn_cc) != 0);
    s->snap.vpn_connected = found;
    snprintf(s->snap.vpn_cc, sizeof(s->snap.vpn_cc), "%s", cc);
    snprintf(s->snap.vpn_iface, sizeof(s->snap.vpn_iface), "%s", iface);
    return ch;
}

static bool refresh_wifi(SysSync *s) {
    if (!s->sys_bus) return false;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *rep = NULL;
    int r = sd_bus_call_method(s->sys_bus, "net.connman.iwd", "/",
                               "org.freedesktop.DBus.ObjectManager", "GetManagedObjects",
                               &err, &rep, "");
    if (r < 0) {
        sd_bus_error_free(&err);
        return false;
    }

    bool powered = false, conn = false;
    char conn_net[256] = {0};
    char ssid[64] = {0};

    typedef struct { char path[256]; char name[64]; } NetPair;
    NetPair nets[64];
    int n_nets = 0;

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
                        if (sd_bus_message_enter_container(rep, 'a', "{sv}") >= 0) {
                            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                                const char *k = NULL;
                                sd_bus_message_read(rep, "s", &k);
                                if (k && strcmp(k, "Powered") == 0) {
                                    int b = 0;
                                    if (sd_bus_message_enter_container(rep, 'v', "b") >= 0) {
                                        sd_bus_message_read(rep, "b", &b);
                                        if (b) powered = true;
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else sd_bus_message_skip(rep, "v");
                                sd_bus_message_exit_container(rep);
                            }
                            sd_bus_message_exit_container(rep);
                        }
                    } else if (iface && strcmp(iface, "net.connman.iwd.Station") == 0) {
                        if (sd_bus_message_enter_container(rep, 'a', "{sv}") >= 0) {
                            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                                const char *k = NULL;
                                sd_bus_message_read(rep, "s", &k);
                                if (k && strcmp(k, "State") == 0) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                                        if (sd_bus_message_read(rep, "s", &v) >= 0 && v && strcmp(v, "connected") == 0)
                                            conn = true;
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else if (k && strcmp(k, "ConnectedNetwork") == 0) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "o") >= 0) {
                                        if (sd_bus_message_read(rep, "o", &v) >= 0 && v)
                                            snprintf(conn_net, sizeof(conn_net), "%s", v);
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else sd_bus_message_skip(rep, "v");
                                sd_bus_message_exit_container(rep);
                            }
                            sd_bus_message_exit_container(rep);
                        }
                    } else if (iface && strcmp(iface, "net.connman.iwd.Network") == 0) {
                        if (sd_bus_message_enter_container(rep, 'a', "{sv}") >= 0) {
                            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                                const char *k = NULL;
                                sd_bus_message_read(rep, "s", &k);
                                if (k && strcmp(k, "Name") == 0 && n_nets < 64) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                                        if (sd_bus_message_read(rep, "s", &v) >= 0 && v) {
                                            snprintf(nets[n_nets].path, sizeof(nets[n_nets].path), "%s", obj);
                                            snprintf(nets[n_nets].name, sizeof(nets[n_nets].name), "%s", v);
                                            n_nets++;
                                        }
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
            sd_bus_message_exit_container(rep);
        }
        sd_bus_message_exit_container(rep);
    }
    sd_bus_message_unref(rep);

    if (conn && conn_net[0]) {
        for (int i = 0; i < n_nets; i++) {
            if (strcmp(nets[i].path, conn_net) == 0) {
                snprintf(ssid, sizeof(ssid), "%s", nets[i].name);
                break;
            }
        }
    }
    bool ch = (powered != s->snap.wifi_powered || conn != s->snap.wifi_connected ||
               strcmp(ssid, s->snap.wifi_ssid) != 0);
    s->snap.wifi_powered = powered;
    s->snap.wifi_connected = conn;
    snprintf(s->snap.wifi_ssid, sizeof(s->snap.wifi_ssid), "%s", ssid);
    return ch;
}

static bool refresh_bluetooth(SysSync *s) {
    if (!s->sys_bus) return false;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *rep = NULL;
    int r = sd_bus_call_method(s->sys_bus, "org.bluez", "/",
                               "org.freedesktop.DBus.ObjectManager", "GetManagedObjects",
                               &err, &rep, "");
    if (r < 0) {
        sd_bus_error_free(&err);
        return false;
    }

    bool powered = false, conn = false;
    char alias[64] = {0};
    int bat = -1;

    if (sd_bus_message_enter_container(rep, 'a', "{oa{sa{sv}}}") >= 0) {
        while (sd_bus_message_enter_container(rep, 'e', "oa{sa{sv}}") > 0) {
            const char *obj = NULL;
            if (sd_bus_message_read(rep, "o", &obj) < 0) {
                sd_bus_message_skip(rep, "a{sa{sv}}");
                sd_bus_message_exit_container(rep);
                continue;
            }
            bool dev_conn = false;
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
                                    int b = 0;
                                    if (sd_bus_message_enter_container(rep, 'v', "b") >= 0) {
                                        sd_bus_message_read(rep, "b", &b);
                                        if (b) powered = true;
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else sd_bus_message_skip(rep, "v");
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
                                    int b = 0;
                                    if (sd_bus_message_enter_container(rep, 'v', "b") >= 0) {
                                        sd_bus_message_read(rep, "b", &b);
                                        if (b) dev_conn = true;
                                        sd_bus_message_exit_container(rep);
                                    }
                                } else if (k && strcmp(k, "Alias") == 0) {
                                    const char *v = NULL;
                                    if (sd_bus_message_enter_container(rep, 'v', "s") >= 0) {
                                        if (sd_bus_message_read(rep, "s", &v) >= 0 && v)
                                            snprintf(dev_alias, sizeof(dev_alias), "%s", v);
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
                                const char *k = NULL;
                                sd_bus_message_read(rep, "s", &k);
                                if (k && strcmp(k, "Percentage") == 0) {
                                    uint8_t pct = 0;
                                    if (sd_bus_message_enter_container(rep, 'v', "y") >= 0) {
                                        if (sd_bus_message_read(rep, "y", &pct) >= 0) dev_bat = (int)pct;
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
            if (dev_conn && !conn) {
                conn = true;
                snprintf(alias, sizeof(alias), "%s", dev_alias);
                bat = dev_bat;
            }
            sd_bus_message_exit_container(rep);
        }
        sd_bus_message_exit_container(rep);
    }
    sd_bus_message_unref(rep);

    bool ch = (powered != s->snap.bt_powered || conn != s->snap.bt_connected ||
               strcmp(alias, s->snap.bt_alias) != 0 || bat != s->snap.bt_battery);
    s->snap.bt_powered = powered;
    s->snap.bt_connected = conn;
    snprintf(s->snap.bt_alias, sizeof(s->snap.bt_alias), "%s", alias);
    s->snap.bt_battery = bat;
    snprintf(s->snap.bt_codec, sizeof(s->snap.bt_codec), "%s", conn ? "Bluetooth" : "");
    return ch;
}

static bool refresh_dnd(SysSync *s) {
    if (!s->sess_bus) return false;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *rep = NULL;
    int r = sd_bus_call_method(s->sess_bus, "org.freedesktop.Notifications",
                               "/org/freedesktop/Notifications",
                               "org.voidrose.Notify", "GetDnd",
                               &err, &rep, "");
    if (r < 0) {
        sd_bus_error_free(&err);
        return false;
    }
    int dnd = 0;
    sd_bus_message_read(rep, "b", &dnd);
    sd_bus_message_unref(rep);
    bool b = (dnd != 0);
    bool ch = (b != s->snap.dnd);
    s->snap.dnd = b;
    return ch;
}

static void refresh_time_and_sysinfo(SysSync *s) {
    /* OS Release */
    snprintf(s->snap.os_name, sizeof(s->snap.os_name), "Arch Linux");
    FILE *f = fopen("/etc/os-release", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "PRETTY_NAME=", 12) == 0) {
                char *v = line + 12;
                if (*v == '"') v++;
                char *e = v + strlen(v);
                while (e > v && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == '"')) *--e = '\0';
                snprintf(s->snap.os_name, sizeof(s->snap.os_name), "%.63s", v);
                break;
            }
        }
        fclose(f);
    }

    struct utsname u;
    if (uname(&u) == 0) snprintf(s->snap.kernel, sizeof(s->snap.kernel), "Linux %.57s", u.release);

    /* Mango version */
    FILE *mp = popen("mmsg get version 2>/dev/null", "r");
    snprintf(s->snap.mango_ver, sizeof(s->snap.mango_ver), "MangoWM");
    if (mp) {
        char buf[128] = {0};
        if (fgets(buf, sizeof(buf), mp)) {
            char *v = strstr(buf, "\"version\":\"");
            if (v) {
                v += 11;
                char *q = strchr(v, '"');
                if (q) *q = '\0';
                char *par = strchr(v, '(');
                if (par) *par = '\0';
                snprintf(s->snap.mango_ver, sizeof(s->snap.mango_ver), "MangoWM %s", v);
            }
        }
        pclose(mp);
    }

    char vendor[64] = {0}, prod[64] = {0};
    read_line("/sys/devices/virtual/dmi/id/sys_vendor", vendor, sizeof(vendor));
    read_line("/sys/devices/virtual/dmi/id/product_name", prod, sizeof(prod));
    if (vendor[0] && prod[0]) snprintf(s->snap.host_model, sizeof(s->snap.host_model), "%.46s %.46s", vendor, prod);
    else if (prod[0]) snprintf(s->snap.host_model, sizeof(s->snap.host_model), "%s", prod);

    f = fopen("/proc/cpuinfo", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "model name", 10) == 0) {
                char *c = strchr(line, ':');
                if (c) {
                    c++;
                    while (*c && isspace((unsigned char)*c)) c++;
                    size_t l = strlen(c);
                    while (l > 0 && isspace((unsigned char)c[l - 1])) c[--l] = '\0';
                    snprintf(s->snap.cpu_model, sizeof(s->snap.cpu_model), "%s", c);
                }
                break;
            }
        }
        fclose(f);
    }

    f = fopen("/proc/meminfo", "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof(line), f)) {
            unsigned long kb = 0;
            if (sscanf(line, "MemTotal: %lu kB", &kb) == 1) {
                s->snap.ram_gib = (double)kb / (1024.0 * 1024.0);
                break;
            }
        }
        fclose(f);
    }

    char zsz[64];
    if (read_line("/sys/block/zram0/disksize", zsz, sizeof(zsz))) {
        s->snap.zram_gib = atof(zsz) / (1024.0 * 1024.0 * 1024.0);
    }

    struct statvfs sv;
    if (statvfs("/", &sv) == 0 && sv.f_blocks > 0) {
        double tot = (double)sv.f_blocks * (double)sv.f_frsize;
        double avail = (double)sv.f_bavail * (double)sv.f_frsize;
        s->snap.disk_total_gib = tot / (1024.0 * 1024.0 * 1024.0);
        s->snap.disk_used_gib = (tot - avail) / (1024.0 * 1024.0 * 1024.0);
    }

    /* Locale */
    const char *loc = getenv("LANG");
    snprintf(s->snap.locale, sizeof(s->snap.locale), "%s", (loc && *loc) ? loc : "en_US.UTF-8");

    /* Timezone & NTP via systemd-timedated */
    snprintf(s->snap.timezone, sizeof(s->snap.timezone), "America/Sao_Paulo");
    if (s->sys_bus) {
        char *tz = NULL;
        int ntp = 0;
        if (sd_bus_get_property_string(s->sys_bus, "org.freedesktop.timedate1",
                                       "/org/freedesktop/timedate1", "org.freedesktop.timedate1",
                                       "Timezone", NULL, &tz) >= 0 && tz) {
            snprintf(s->snap.timezone, sizeof(s->snap.timezone), "%s", tz);
            free(tz);
        }
        if (sd_bus_get_property_trivial(s->sys_bus, "org.freedesktop.timedate1",
                                        "/org/freedesktop/timedate1", "org.freedesktop.timedate1",
                                        "NTP", NULL, 'b', &ntp) >= 0) {
            s->snap.ntp_enabled = (ntp != 0);
        }
    }
}

static int on_iwd_signal(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)m; (void)err;
    ((SysSync *)ud)->iwd_dirty = true;
    return 0;
}

static int on_bt_signal(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)m; (void)err;
    ((SysSync *)ud)->bt_dirty = true;
    return 0;
}

static int on_dnd_signal(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    SysSync *s = ud;
    int dnd = 0;
    if (sd_bus_message_read(m, "b", &dnd) >= 0) {
        s->snap.dnd = (dnd != 0);
        s->sess_dirty = true;
    }
    return 0;
}

static int on_notif_closed_signal(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)m; (void)err;
    SysSync *s = ud;
    s->notif_dirty = true;
    s->sess_dirty = true;
    return 0;
}

static void setup_inotify(SysSync *s) {
    s->inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    s->wd_widgets = s->wd_state = s->wd_swayidle = s->wd_mango = s->wd_wllink = -1;
    if (s->inotify_fd < 0) return;

    const char *xdg_cfg = getenv("XDG_CONFIG_HOME");
    const char *xdg_st = getenv("XDG_STATE_HOME");
    const char *home = getenv("HOME");
    char cfg[PATH_MAX], st[PATH_MAX], p[PATH_MAX];
    if (xdg_cfg && xdg_cfg[0]) snprintf(cfg, sizeof(cfg), "%s", xdg_cfg);
    else snprintf(cfg, sizeof(cfg), "%s/.config", home ? home : "/tmp");
    if (xdg_st && xdg_st[0]) snprintf(st, sizeof(st), "%s", xdg_st);
    else snprintf(st, sizeof(st), "%s/.local/state", home ? home : "/tmp");

    uint32_t mask = IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE;
    snprintf(p, sizeof(p), "%.3900s/wl-widgets", cfg);
    s->wd_widgets = inotify_add_watch(s->inotify_fd, p, mask);
    s->wd_state = inotify_add_watch(s->inotify_fd, st, mask);
    snprintf(p, sizeof(p), "%.3900s/swayidle", cfg);
    s->wd_swayidle = inotify_add_watch(s->inotify_fd, p, mask);
    snprintf(p, sizeof(p), "%.3900s/mango", cfg);
    s->wd_mango = inotify_add_watch(s->inotify_fd, p, mask);
    snprintf(p, sizeof(p), "%.3900s/wllink", cfg);
    s->wd_wllink = inotify_add_watch(s->inotify_fd, p, mask);
}

SysSync *sys_sync_create(void) {
    SysSync *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->udev_fd = -1;
    s->inotify_fd = -1;
    s->sig_fd = -1;
    s->snap.bt_battery = -1;

    discover_sysfs(s);
    detect_wifi_dev(s);

    /* libudev monitor for zero-polling backlight & battery sync */
    s->udev = udev_new();
    if (s->udev) {
        s->udev_mon = udev_monitor_new_from_netlink(s->udev, "udev");
        if (s->udev_mon) {
            udev_monitor_filter_add_match_subsystem_devtype(s->udev_mon, "backlight", NULL);
            udev_monitor_filter_add_match_subsystem_devtype(s->udev_mon, "power_supply", NULL);
            udev_monitor_enable_receiving(s->udev_mon);
            s->udev_fd = udev_monitor_get_fd(s->udev_mon);
        }
    }

    /* sd-bus connections (matches wlbar's exact signal bindings) */
    if (sd_bus_open_system(&s->sys_bus) >= 0) {
        sd_bus_match_signal(s->sys_bus, &s->iwd_slot, "net.connman.iwd", NULL,
                            "org.freedesktop.DBus.Properties", "PropertiesChanged",
                            on_iwd_signal, s);
        sd_bus_match_signal(s->sys_bus, &s->bt_prop_slot, "org.bluez", NULL,
                            "org.freedesktop.DBus.Properties", "PropertiesChanged",
                            on_bt_signal, s);
        sd_bus_match_signal(s->sys_bus, &s->bt_om_slot, "org.bluez", "/",
                            "org.freedesktop.DBus.ObjectManager", NULL,
                            on_bt_signal, s);
    }
    if (sd_bus_open_user(&s->sess_bus) >= 0) {
        sd_bus_match_signal(s->sess_bus, &s->dnd_slot, "org.freedesktop.Notifications",
                            "/org/freedesktop/Notifications", "org.voidrose.Notify",
                            "DndChanged", on_dnd_signal, s);
        sd_bus_match_signal(s->sess_bus, &s->notif_closed_slot, "org.freedesktop.Notifications",
                            "/org/freedesktop/Notifications", "org.freedesktop.Notifications",
                            "NotificationClosed", on_notif_closed_signal, s);
    }

    setup_inotify(s);

    /* signalfd for clean exit + RTMIN+8..11 parity with wlbar */
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGHUP);
    sigaddset(&mask, SIGRTMIN + 8);
    sigaddset(&mask, SIGRTMIN + 9);
    sigaddset(&mask, SIGRTMIN + 10);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    s->sig_fd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);

    /* Initial read */
    refresh_brightness(s);
    refresh_battery(s);
    refresh_power_profile(s);
    refresh_idle(s);
    refresh_vpn(s);
    refresh_wifi(s);
    refresh_bluetooth(s);
    refresh_dnd(s);
    sys_sync_refresh_notif_history(s);
    refresh_time_and_sysinfo(s);
    return s;
}

void sys_sync_destroy(SysSync *s) {
    if (!s) return;
    if (s->iwd_slot) sd_bus_slot_unref(s->iwd_slot);
    if (s->bt_prop_slot) sd_bus_slot_unref(s->bt_prop_slot);
    if (s->bt_om_slot) sd_bus_slot_unref(s->bt_om_slot);
    if (s->dnd_slot) sd_bus_slot_unref(s->dnd_slot);
    if (s->notif_closed_slot) sd_bus_slot_unref(s->notif_closed_slot);
    if (s->sys_bus) sd_bus_unref(s->sys_bus);
    if (s->sess_bus) sd_bus_unref(s->sess_bus);
    if (s->udev_mon) udev_monitor_unref(s->udev_mon);
    if (s->udev) udev_unref(s->udev);
    if (s->inotify_fd >= 0) close(s->inotify_fd);
    if (s->sig_fd >= 0) close(s->sig_fd);
    free(s);
}

int sys_sync_udev_fd(const SysSync *s)    { return s ? s->udev_fd : -1; }
int sys_sync_sysbus_fd(const SysSync *s)  { return (s && s->sys_bus) ? sd_bus_get_fd(s->sys_bus) : -1; }
int sys_sync_sessbus_fd(const SysSync *s) { return (s && s->sess_bus) ? sd_bus_get_fd(s->sess_bus) : -1; }
int sys_sync_inotify_fd(const SysSync *s) { return s ? s->inotify_fd : -1; }
int sys_sync_sig_fd(const SysSync *s)     { return s ? s->sig_fd : -1; }
const SysSnapshot *sys_sync_snap(const SysSync *s) { return s ? &s->snap : NULL; }

unsigned sys_sync_on_udev(SysSync *s) {
    if (!s || !s->udev_mon) return SYS_EV_NONE;
    bool bl = false, ps = false;
    struct udev_device *dev;
    while ((dev = udev_monitor_receive_device(s->udev_mon)) != NULL) {
        const char *sub = udev_device_get_subsystem(dev);
        if (sub && strcmp(sub, "backlight") == 0) bl = true;
        else if (sub && strcmp(sub, "power_supply") == 0) ps = true;
        udev_device_unref(dev);
    }
    unsigned ev = SYS_EV_NONE;
    if (bl && refresh_brightness(s)) ev |= SYS_EV_POWER;
    if (ps) {
        if (refresh_battery(s)) ev |= SYS_EV_POWER;
        if (refresh_power_profile(s)) ev |= SYS_EV_POWER;
    }
    return ev;
}

unsigned sys_sync_on_sysbus(SysSync *s) {
    if (!s || !s->sys_bus) return SYS_EV_NONE;
    s->iwd_dirty = false;
    s->bt_dirty = false;
    while (sd_bus_process(s->sys_bus, NULL) > 0) {}
    unsigned ev = SYS_EV_NONE;
    if (s->iwd_dirty) {
        refresh_wifi(s);
        ev |= SYS_EV_NET;
    }
    if (s->bt_dirty) {
        refresh_bluetooth(s);
        ev |= SYS_EV_BT;
    }
    return ev;
}

unsigned sys_sync_on_sessbus(SysSync *s) {
    if (!s || !s->sess_bus) return SYS_EV_NONE;
    s->sess_dirty = false;
    s->notif_dirty = false;
    while (sd_bus_process(s->sess_bus, NULL) > 0) {}
    if (s->notif_dirty) sys_sync_refresh_notif_history(s);
    return s->sess_dirty ? SYS_EV_NOTIF : SYS_EV_NONE;
}

unsigned sys_sync_on_inotify(SysSync *s) {
    if (!s || s->inotify_fd < 0) return SYS_EV_NONE;
    unsigned ev = SYS_EV_NONE;
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    ssize_t nr;
    while ((nr = read(s->inotify_fd, buf, sizeof(buf))) > 0) {
        for (char *p = buf; p < buf + nr; ) {
            struct inotify_event *ie = (struct inotify_event *)p;
            if (ie->len > 0) {
                if (ie->wd == s->wd_widgets) {
                    if (strcmp(ie->name, "theme.conf") == 0) ev |= SYS_EV_THEME;
                    else if (strcmp(ie->name, "lock.conf") == 0) ev |= SYS_EV_LOCK;
                } else if (ie->wd == s->wd_state) {
                    if (strcmp(ie->name, "current-wallpaper") == 0) ev |= SYS_EV_WALLPAPER;
                } else if (ie->wd == s->wd_swayidle) {
                    if (strcmp(ie->name, "config") == 0) {
                        refresh_idle(s);
                        ev |= SYS_EV_SWAYIDLE;
                    }
                } else if (ie->wd == s->wd_mango) {
                    if (strcmp(ie->name, "wlset.conf") == 0) ev |= SYS_EV_WLSET_CFG;
                    else if (strcmp(ie->name, "config.conf") == 0) ev |= SYS_EV_MANGO_MAIN;
                } else if (ie->wd == s->wd_wllink) {
                    if (strcmp(ie->name, "shortcuts.conf") == 0) ev |= SYS_EV_PHONE_CFG;
                }
            }
            p += sizeof(*ie) + ie->len;
        }
    }
    return ev;
}

unsigned sys_sync_on_sig(SysSync *s) {
    if (!s || s->sig_fd < 0) return SYS_EV_NONE;
    unsigned ev = SYS_EV_NONE;
    struct signalfd_siginfo si;
    while (read(s->sig_fd, &si, sizeof(si)) == (ssize_t)sizeof(si)) {
        int sig = (int)si.ssi_signo;
        if (sig == SIGINT || sig == SIGTERM) ev |= SYS_EV_QUIT;
        else if (sig == SIGHUP) ev |= SYS_EV_THEME;
        else if (sig == SIGRTMIN + 8) { if (refresh_power_profile(s)) ev |= SYS_EV_POWER; }
        else if (sig == SIGRTMIN + 9) { if (refresh_idle(s)) ev |= SYS_EV_SWAYIDLE; }
        else if (sig == SIGRTMIN + 10) { refresh_vpn(s); ev |= SYS_EV_NET; }
    }
    return ev;
}

/* ---------- Live Mutators (Keep wlbar + wlnotify + wlset in exact lockstep) ---------- */

void sys_sync_set_brightness(SysSync *s, int pct) {
    if (!s) return;
    if (pct < 1) pct = 1;
    if (pct > 100) pct = 100;
    if (pct == s->snap.brightness_pct) return;
    s->snap.brightness_pct = pct;
    char arg[16];
    snprintf(arg, sizeof(arg), "%d%%", pct);
    char *av[] = { "brightnessctl", "-q", "set", arg, NULL };
    util_spawn_bg(av);
}

void sys_sync_set_power_profile(SysSync *s, PowerProfSel p) {
    if (!s || s->snap.gamemode_active) return;
    const char *cmd = "auto";
    switch (p) {
    case PROF_AUTO:     cmd = "auto"; break;
    case PROF_SAVER:    cmd = "power"; break;
    case PROF_BALANCED: cmd = "balance_performance"; break;
    case PROF_PERF:     cmd = "performance"; break;
    }
    s->snap.power_prof = (p == PROF_AUTO) ? (s->snap.ac_online ? PROF_BALANCED : PROF_SAVER) : p;
    char *av[] = { "/usr/local/bin/power-epp-sync", (char *)cmd, NULL };
    util_spawn_bg(av);
}

void sys_sync_set_keep_awake(SysSync *s, bool on) {
    if (!s) return;
    s->snap.keep_awake = on;
    if (on) {
        char *av[] = { "sh", "-c",
            "pkill -x swayidle 2>/dev/null || true; brightnessctl -r >/dev/null 2>&1 || true; "
            "pkill -x -RTMIN+9 wlbar 2>/dev/null || true", NULL };
        util_spawn_bg(av);
    } else {
        char *av[] = { "sh", "-c",
            "pkill -x swayidle 2>/dev/null || true; setsid swayidle >/dev/null 2>&1 </dev/null & "
            "sleep 0.05; pkill -x -RTMIN+9 wlbar 2>/dev/null || true", NULL };
        util_spawn_bg(av);
    }
}

void sys_sync_set_idle_presets(SysSync *s, int dim_preset, int lock_preset) {
    if (!s) return;
    static const int dim_secs[4]  = { 60, 180, 300, 0 };
    static const int lock_secs[4] = { 120, 300, 600, 0 };
    if (dim_preset < 0 || dim_preset > 3) dim_preset = 1;
    if (lock_preset < 0 || lock_preset > 3) lock_preset = 3;
    s->snap.dim_preset = dim_preset;
    s->snap.lock_preset = lock_preset;

    char path[PATH_MAX], buf[1024];
    swayidle_path(path, sizeof(path));
    int n = snprintf(buf, sizeof(buf), "# Idle pipeline (managed by Display menu)\n");
    if (dim_secs[dim_preset] > 0) {
        n += snprintf(buf + n, sizeof(buf) - (size_t)n,
                      "timeout %d 'brightnessctl -s && brightnessctl s 1%%' resume 'brightnessctl -r'\n",
                      dim_secs[dim_preset]);
    }
    if (lock_secs[lock_preset] > 0) {
        int ls = lock_secs[lock_preset];
        n += snprintf(buf + n, sizeof(buf) - (size_t)n,
                      "timeout %d '/home/gabs/.local/bin/lockwl -f'\n"
                      "timeout %d 'wlopm --off \"*\"' resume 'wlopm --on \"*\"'\n"
                      "timeout %d 'systemctl suspend'\n",
                      ls, ls + 180, ls + 380);
    }
    n += snprintf(buf + n, sizeof(buf) - (size_t)n,
                  "before-sleep '/home/gabs/.local/bin/lockwl -f'\n");
    if (n <= 0 || (size_t)n >= sizeof(buf)) return;
    util_write_atomic(path, buf, (size_t)n);

    if (!getenv("WLSET_NO_RELOAD")) {
        if (!s->snap.keep_awake) {
            char *av[] = { "sh", "-c",
                "pkill -x swayidle 2>/dev/null || true; sleep 0.05; "
                "setsid swayidle >/dev/null 2>&1 </dev/null &", NULL };
            util_spawn_bg(av);
        }
        signal_wlbar(9);
    }
}

void sys_sync_set_wifi_powered(SysSync *s, bool on) {
    if (!s) return;
    s->snap.wifi_powered = on;
    if (!on) { s->snap.wifi_connected = false; s->snap.wifi_ssid[0] = '\0'; }
    char *av[] = { "iwctl", "device", s->wifi_dev, "set-property", "Powered", on ? "on" : "off", NULL };
    util_spawn_bg(av);
}

void sys_sync_toggle_vpn(SysSync *s) {
    if (!s) return;
    const char *act = s->snap.vpn_connected ? "down" : "quick";
    s->snap.vpn_connected = !s->snap.vpn_connected;
    char pid_s[24];
    snprintf(pid_s, sizeof(pid_s), "%d", (int)getpid());
    char *av[] = { "sh", "-c",
        "sudo -n /usr/local/bin/wg-switch \"$1\" >/dev/null 2>&1; "
        "pkill -x -RTMIN+10 wlbar 2>/dev/null || true; "
        "kill -RTMIN+10 \"$2\" 2>/dev/null || true",
        "_", (char *)act, pid_s, NULL };
    util_spawn_bg(av);
}

void sys_sync_set_bt_powered(SysSync *s, bool on) {
    if (!s) return;
    s->snap.bt_powered = on;
    if (!on) { s->snap.bt_connected = false; s->snap.bt_alias[0] = '\0'; }
    char *av[] = { "bluetoothctl", "power", on ? "on" : "off", NULL };
    util_spawn_bg(av);
}

void sys_sync_set_dnd(SysSync *s, bool on) {
    if (!s || !s->sess_bus) return;
    s->snap.dnd = on;
    sd_bus_call_method(s->sess_bus, "org.freedesktop.Notifications",
                       "/org/freedesktop/Notifications",
                       "org.voidrose.Notify", "SetDnd",
                       NULL, NULL, "b", on ? 1 : 0);
}

void sys_sync_refresh_notif_history(SysSync *s) {
    if (!s) return;
    s->snap.n_notif_hist = 0;
    if (!s->sess_bus) return;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *rep = NULL;
    int r = sd_bus_call_method(s->sess_bus, "org.freedesktop.Notifications",
                               "/org/freedesktop/Notifications",
                               "org.voidrose.Notify", "ListHistory",
                               &err, &rep, "");
    if (r < 0) {
        sd_bus_error_free(&err);
        return;
    }
    if (sd_bus_message_enter_container(rep, 'a', "(ussssxsy)") >= 0) {
        uint32_t id = 0;
        const char *app = "", *sum = "", *body = "", *ico = "", *act = "";
        int64_t ts = 0;
        uint8_t urg = 1;
        while (s->snap.n_notif_hist < MAX_NOTIF_HIST &&
               sd_bus_message_read(rep, "(ussssxsy)", &id, &app, &sum, &body, &ico, &ts, &act, &urg) > 0) {
            NotifHistItem *it = &s->snap.notif_hist[s->snap.n_notif_hist++];
            it->id = id;
            snprintf(it->app, sizeof(it->app), "%.63s", app ? app : "");
            snprintf(it->summary, sizeof(it->summary), "%.127s", sum ? sum : "");
            snprintf(it->body, sizeof(it->body), "%.159s", body ? body : "");
            it->ts_ms = (long long)ts;
            it->urgency = (int)urg;
        }
        sd_bus_message_exit_container(rep);
    }
    sd_bus_message_unref(rep);
}

void sys_sync_notif_remove(SysSync *s, unsigned int id) {
    if (!s || !s->sess_bus) return;
    sd_bus_call_method(s->sess_bus, "org.freedesktop.Notifications",
                       "/org/freedesktop/Notifications",
                       "org.voidrose.Notify", "RemoveHistory",
                       NULL, NULL, "u", (uint32_t)id);
    sys_sync_refresh_notif_history(s);
}

void sys_sync_notif_clear(SysSync *s) {
    if (!s || !s->sess_bus) return;
    sd_bus_call_method(s->sess_bus, "org.freedesktop.Notifications",
                       "/org/freedesktop/Notifications",
                       "org.voidrose.Notify", "ClearHistory",
                       NULL, NULL, "");
    s->snap.n_notif_hist = 0;
}

void sys_sync_notif_send_test(void) {
    char *av[] = { "notify-send", "-a", "wlset", "Settings", "Test notification", NULL };
    util_spawn_bg(av);
}

bool sys_sync_set_ntp(SysSync *s, bool on) {
    if (!s || !s->sys_bus) return false;
    int r = sd_bus_call_method(s->sys_bus, "org.freedesktop.timedate1",
                               "/org/freedesktop/timedate1",
                               "org.freedesktop.timedate1", "SetNTP",
                               NULL, NULL, "bb", on ? 1 : 0, 1);
    if (r >= 0) s->snap.ntp_enabled = on;
    return r >= 0;
}

bool sys_sync_set_timezone(SysSync *s, const char *tz) {
    if (!s || !s->sys_bus || !tz || !*tz) return false;
    int r = sd_bus_call_method(s->sys_bus, "org.freedesktop.timedate1",
                               "/org/freedesktop/timedate1",
                               "org.freedesktop.timedate1", "SetTimezone",
                               NULL, NULL, "sb", tz, 1);
    if (r >= 0) snprintf(s->snap.timezone, sizeof(s->snap.timezone), "%s", tz);
    return r >= 0;
}

void sys_sync_format_about(const SysSync *s, char *out, size_t sz) {
    if (!s || !out || sz == 0) return;
    const SysSnapshot *sn = &s->snap;
    snprintf(out, sz,
             "OS: %s\nKernel: %s\nCompositor: %s\nHost: %s\nCPU: %s\n"
             "Memory: %.1f GiB RAM + %.1f GiB zram\nDisk (/): %.1f / %.1f GiB\n"
             "Locale: %s\nTimezone: %s\n",
             sn->os_name, sn->kernel, sn->mango_ver, sn->host_model, sn->cpu_model,
             sn->ram_gib, sn->zram_gib, sn->disk_used_gib, sn->disk_total_gib,
             sn->locale, sn->timezone);
}
